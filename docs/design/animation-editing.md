# Animation editing: clips, keys, component properties, retargeting, previews (the me.animation package)

Design note for extending the `me.animation` package (starting version 0.4) with full animation editing in the editor:
custom `.clip` clips with keys for bones and arbitrary component fields, playback in ECS on both sides of the network,
a correction layer over imported clips, retargeting, previews and posing tools. It describes the starting state
checked in the code, the decisions (and the places where the code changed the plan), file formats, addressing, systems and their
order, the network, previews, stages and open issues. Each stage is a separate commit ("Animation editing, stage N: …").

Stage status: the [Progress](#10-progress) section. Measurements: [animation-editing-benchmark.md](animation-editing-benchmark.md).

---

## 1. Starting state (checked in the code)

| Area | What exists | Where |
|---|---|---|
| Clips | `.anim` in `Library/Imported/<id>.anim` (v2): all clips of a model file. A header with metadata (name, length, `sampleRate`, `frameCount`, flags, `rootVelocity`, track count, key offset), then the keys. A track = a bone by name (`nameHash`, FNV-1a), T/R/S channels: one key (constant) or one per frame. Sampling: two reads and `lerp`/`nlerp`. `readClips(..., metadataOnly)` reads only the metadata (server). | `AnimationClip.h/.cpp` |
| Skeleton | `.skel`: bones (name, parent, rest, inverse bind, box). Lookup by hash, linear. Duplicate names are not detected. | `Skeleton.h/.cpp` |
| Components | `AnimationPlayer { clip[64], clips (Asset), speed, fade, flags, sequence }`, `AnimationParameters` (8 slots), `Animator { controller, state, sequence, speed }`, the event `AnimationEvent { entity, nameHash, name[64], state[64] }`. C# mirrors with the same layout. | `AnimationComponents.h`, `Managed/*.cs` |
| Client | `AnimationSystem` (a client `HostSystem`): a loop over entities with a `Model` whose mesh has a skeleton; state in an `unordered_map<EntityId, Instance>`; clip time summed from `dt` since the client saw the change (`sequence`). Cross-fade, blend trees (a shared phase), Animator (follows the state from the server, transitions from `enterState`). | `AnimationSystem.h/.cpp` |
| Server | `AnimatorServerSystem`: state machines (no poses), writes `Animator.state/sequence`, emits gameplay events of states. The server only replicates `AnimationPlayer` (it does not compute clip time). | `AnimationSystem.cpp` |
| Poses in rendering | `SkinPoseSource` (me.rendering): one source per process, `AnimationPackage::pose()` asks `AnimationSystem::forWorld(world)`. The edit world has no `AnimationSystem`, so in edit mode models are in bind pose. The Scene view calls `applySkinPose` for the edit world too, so it is enough for the source to know the poses of the previewed entities. | `SkinnedPose.h`, `EditorViewport.cpp:836`, `WorldView.h` |
| Assets | `.blendtree` and `.animator` have the type `Animation` (`AssetDatabase::typeFromExtension`), read from `Assets/` at runtime with a hot reload every 1 s (`lookupAssetFile`). The game build copies `Library/Imported/*.anim` to the server and the client, `.skel` only to the client, files from `Assets/` (other than models, textures) to both sides. | `AssetDatabase.cpp:50`, `GameBuild.cpp:520` |
| Import | `ModelImporter.cpp`: bones from nodes, clips sampled at 30 Hz (`kClipSampleRate`), `makeInPlace` (the horizontal component of the root bone → `rootVelocity`), clip names (`clipName`: "mixamo.com" → the file name). Reimport when `clipFileVersion(.anim) < kClipFileVersion`. | `me.modelimport.assimp/editor/ModelImporter.cpp` |
| Component registry | `FieldDesc { name, offset, size, kind, mode, quant…, assetTypes, flags }`, `FieldKind` (Raw, Bool, Int, UInt, Float, Vec3, Asset, String, Quat), `SyncMode` (None, Unreliable, Reliable, OwnerOnly). Field flags: `kFieldAngle`, `kFieldTransient`. C# registers a mirror of a C++ component only after checking its size (the C++ description wins). | `ComponentRegistry.h`, `ManagedModule.cpp:95` |
| World | Dense pools; `get` is a hash lookup; `entitiesWith(c)[i]` + `denseData(c)` make it possible to remember an index and check it in O(1) (`entitiesWith(c)[i] == e`). `trackStructuralChanges` already has one consumer (the server's AOI); a second would "eat" the changes. | `World.h` |
| Scenes and prefabs | JSON, components and fields by name. `"id"` is the entity number at the time of saving; `loadPrefabEntities` assigns new numbers and remaps `Attachment::parent`. Duplication in the editor: `EditScene::duplicate` = saving the entity without `id` and loading it (the copy stays in the same `Attachment` tree, because `parent` is copied). Upgraders: `registerSceneUpgrader`. | `Scene.h/.cpp`, `editor/src/EditScene.cpp:329` |
| `Attachment` | `parent`, `localPosition`, `localRotation`, `bone[64]`. Server: `updateAttachments` after the tick. Client: `sampleTransform` computes the child from the interpolated parent (or its bone). | `Builtins.h/.cpp`, `ClientHost.cpp:740` |
| Network | `MapInstance::replicate` compares a component's data with a shadow copy (`reliableSent`, `acked`) using a mask of all fields of the given mode; no per-entity mask. Tick: package systems run before `++tick_`, so the state after tick `T` (`currentTick() == T`) goes out with number `T + 1`. Client: `renderTick()` = the estimated server tick − `interpolationDelay`; `sampleTransform` interpolates the history of `Transform` samples (it does not read the live component if there is history). | `MapInstance.cpp:90, 519`, `ClientHost.cpp:720` |
| Physics | A `Kinematic` body on the server goes through `MoveKinematic(position from Transform, dt)` in `sync`; Jolt computes the velocity from that, so a character (`CharacterVirtual::UpdateGroundVelocity`) rides along with a platform. `sync` is called after package systems, before `step`. On the client, bodies are kinematic proxies set from `Transform`. | `JoltPhysicsWorld.cpp:537, 928` |
| Editor | `EditorPackage`: windows, `drawAssetInspector`, `drawSceneOverlay`, `sceneTool`, `renderOffscreen`, `registerTools` (MCP). Undo: `UndoService` + `UndoStack` / `SnapshotUndo`; a window binds its stack while drawing. Offscreen previews: their own `render::SceneRenderer` (`VfxPreview`). Timeline: `AudioDesigner`. | `EditorPackage.h`, `Undo.h`, `me.vfx/editor/VfxPreview.*`, `me.audio/editor/AudioDesigner.*` |

## 2. Decisions and plan changes

Assumptions from the task that look different after reading the code (or needed to be made precise):

1. **`AnimationTarget` is in the package, not in the core.** The core gets only a general mechanism: the field flag
   `kFieldUniqueOnCopy` (ComponentRegistry.h). When duplicating an entity (`EditScene::duplicate`) the editor gives
   such fields a new random value (when it was non-zero); loading a scene / prefab does not change them. That way
   the core knows nothing about animation, and the behaviour on duplication and instantiation is exactly as
   planned: a copy of a part in the same tree gets a new id, 100 instances of a door prefab share the same part ids.
2. **The start tick: `startTick` + `startTime` in `AnimationPlayer` and `startTick` in `Animator`** (new fields at the end
   of the structs, the C# mirrors too). The tick alone is not enough, because `speed` and pause change during the clip: on
   every speed / pause change the server "rebases" (`startTime` = the clip time at the moment of the change, `startTick` =
   the tick of the change), so the clip time is always `startTime + (tick − startTick) · tickDt · speed` (paused: `startTime`).
   `startTick` is written by **the server system** (not C#): it sees the change of `sequence` / clip in the same tick in which
   game code made it, so both changes go to the client in the same message. The value is the number of the state in which
   the change goes out (`currentTick() + 1`), i.e. the same scale as the client's `renderTick()`.
   The client starts the clip (cross-fade) when `renderTick() ≥ startTick`: at the same moment at which it shows the
   interpolated `Transform` of that tick; a late-joining player computes the right phase at once. Client-local entities
   (`e ≥ kFirstLocalEntity`) and `startTick == 0` (a world without a server, e.g. a preview) compute time from `dt` as before.
3. **The mask of driven fields is in `MapInstance`, not in the component.** `MapInstance::setDrivenFields(e, c, mask)`:
   these fields take no part in the comparison with the shadow (neither reliable nor unreliable). Clearing the mask
   brings the difference with the shadow back, so **the final value goes out by itself, once** (without a separate mechanism).
   A spawn (also for a late joiner) sends the full component; the client overwrites the driven fields at once anyway.
   On the client side `ClientHost::setTransformDriven(e, bits)`: `sampleTransform` takes the driven parts of
   `Transform` from the live component (written by the animation system at the interpolation time), and keeps
   interpolating the rest from history.
4. **Who computes a field** (the track's `auto` mode):
   | field | server | client |
   |---|---|---|
   | replicated (`Unreliable` / `Reliable` / `OwnerOnly`) | computes, does not send | computes |
   | `None` in a component that has any replicated field or exists on the client | no | computes |
   | `None` in a component without replicated fields that exists on the server | computes | computes, if the component exists on the client |
   The registry does not say whether a C# component is "server" (Game.Server) or shared; both look the same. Hence
   the rule in the third row: fields of a component without replication are computed by every side that has the component (the cost
   on the server is negligible, and the result correct). A track can override this: `"side": "client" | "server" | "both"`.
5. **Bone poses in the edit world: explicit poses in the package's pose source**, not an `AnimationSystem` in the edit world.
   `anim::PoseOverrides` (package runtime): `set(world, entity, skeleton, local pose)` computes the palette;
   `AnimationPackage::pose()` asks the world's system first, then the overrides. The Animation window and the Preview window
   put preview poses there; nothing in the edit world changes (the scene is not dirtied).
6. **Physics unchanged.** `MoveKinematic` already computes the body's velocity from the displacement, and the character takes the
   ground velocity. The server property system is a `HostSystem`, so it runs after gameplay and before `physics.sync/step`
   of the same tick: a door with a collider moves its body in the same tick. A character is moved in
   `moveCharacters` at the start of the tick, so it reacts to platform movement with a one-tick delay (as it does to
   any movement driven from C#).
7. **Property curves at runtime: samples**, like bones (a decision after measuring, see the benchmark: a sample is two
   reads and a `lerp`, a Hermite segment is a segment lookup + a polynomial). Stepped channels (`Bool`, `Int`,
   `UInt`, `Asset`) as a list of keys. The clip's `sampleRate`: 30 (default) or 60.
8. **One compiled format for clips from models and `.clip`.** A `.clip` compiles to
   `Library/Imported/<id>.anim` (the same reader, the same `AnimationAssets::clips(id)`), so `AnimationPlayer`,
   blend trees and Animator states play a `.clip` through the same `clips` / `motion` field. The `.anim` v3 file has three
   parts: metadata (with events, markers and addresses), property tracks, bone tracks. The server reads
   the first two (`ClipLoad::Properties`), the client everything. v1/v2 files are still read; the model importer does not
   force a reimport because of v3 (the reimport threshold stays at v2).
9. **A `.clip` is compiled by the package's editor importer**, and at runtime (play mode in the editor) it is also
   reloaded: `AnimationAssets` checks the `.anim` write time every 1 s, so saving a `.clip` in the editor →
   import → a new `.anim` → the clip is swapped in the game (like a `.blendtree`). The game build gets the `.anim` as before.
10. **Binding (address → memory) without name lookups in the loop.** Once per (clip, entity) pair the address is
    turned into `(target entity, ComponentId, offset, kind)`; per frame only the remembered index into the dense pool
    is checked (`entitiesWith(c)[i] == target`, O(1)): when the component has moved (swap-remove), one
    `denseIndex`; when it is gone, the track waits to be resolved again. Targets in the `Attachment` tree are
    re-verified every 0.5 s (a parent change / a new part), without a second consumer of the change log.
11. **Events of `.clip` clips come from the metadata.** `AnimationEvent` gets `value` (float), `text[32]` and
    `clip[64]` at the end; for Animator state events `clip` is empty. The server emits gameplay events, clients
    cosmetic ones; when blending, only from a motion with a weight ≥ the clip's `eventWeight` (default 0.5).
12. **Additive clips and layers** (stage 7): bones additive relative to a reference pose (the first frame or
    another clip), additive properties add the difference to the base value.

## 3. Formats

### 3.1 The `.clip` source (JSON, `Assets/**`, type `Animation`)

```json
{
  "version": 1,
  "name": "DoorOpen",
  "length": 1.5,
  "sampleRate": 30,
  "loop": false,
  "additive": false,
  "afterEnd": "keep",
  "eventWeight": 0.5,
  "tracks": [
    { "bone": "Hips", "property": "rotation", "rotation": "euler",
      "curves": [ { "keys": [ {"t": 0, "v": 0}, {"t": 0.5, "v": 30, "interp": "linear"} ] }, {"keys": []}, {"keys": []} ] },
    { "target": "self", "component": "MultiEngine.Transform", "field": "rotation", "rotation": "euler",
      "curves": [ {"keys": []}, {"keys": [ {"t": 0, "v": 0}, {"t": 1.5, "v": 95, "in": 0, "out": 0, "tangent": "free"} ]}, {"keys": []} ] },
    { "target": "5f0c2a9b31d7e804", "label": "Lamp", "component": "MultiEngine.PointLight", "field": "intensity",
      "side": "client", "curves": [ {"keys": [ {"t": 0, "v": 0}, {"t": 0.1, "v": 800} ]} ] }
  ],
  "events": [ {"t": 1.4, "name": "Opened", "server": true, "value": 0, "text": ""} ],
  "markers": [ {"t": 0.25, "name": "FootL"} ]
}
```

* `tracks[]`: either `bone` (a bone by name, `property`: `position` / `rotation` / `scale`), or a field address:
  `target` (`"self"` or 16 hex characters of an `AnimationTarget` id), `label` (the entity name: only for reading and
  for assignment hints), `component`, `field`, optionally `axis` (0/1/2: one axis of a `Vec3`), `side`.
* Curves: as many as there are components: `Float`/axis/`Bool`/`Int`/`UInt`/`Asset` 1, `Vec3` 3, rotation `euler` 3
  (degrees, X = pitch, Y = yaw, Z = roll, the engine's order: `quatFromYawPitchRoll`), rotation `quaternion` 4
  (x, y, z, w; e.g. after a mocap import; with `"interp": "slerp"` the keys interpolate as rotations: held, slerp or
  squad by the key's interpolation, see [animation-studio.md](animation-studio.md)). An empty curve = an unanimated component (the value from the rest pose /
  the field's current value).
* Key: `t` (s), `v`, optionally `in`/`out` (tangents, units/s), `inWeight`/`outWeight`
  (0..1, default 1/3), `interp` (`constant` / `linear` / `cubic`, default `cubic`), `tangent` (`auto` /
  `clamped` / `free` / `broken`, default `clamped`). Fields with the default value are not written (short
  diffs). Stepped kinds ignore tangents; `Asset` writes `v` as a hex id.
* `afterEnd`: `keep` (the field keeps the last value) or `restore` (it returns to the value from before the clip).
* Stage 4: `"base": {"model": "<id>", "clip": "Run"}` + the tracks' `"mode"` (`additive` / `override` with `weight`,
  `from`, `to`, `blend`): a correction layer over an imported clip.
* Validation (`ClipSource::validate`): length > 0, sorted keys, a curve count matching the kind, no
  `Raw`/`String` fields, no components from the forbidden list (`AnimationPlayer`, `Animator`,
  `AnimationParameters`, `AnimationTarget`, `Attachment.parent`, the network components `ServerOnly`/`Static`/
  `Relevance`/`AlwaysRelevant`/`ClientOnly`, `CharacterController`): one list in `ClipSource.cpp`.

### 3.2 The compiled `.anim` v3

```
u32 magic "MEAN", u32 version = 3, u32 clipCount
per clip (metadata):  str name, f32 duration, f32 sampleRate, u32 frameCount, u32 flags, vec3 rootVelocity,
                      u32 boneTracks, u64 boneOffset,
                      f32 eventWeight, u32 events [f32 t, str name, u8 server, f32 value, str text],
                      u32 markers [f32 t, str name],
                      u32 propertyTracks [u64 target, str label, str component, str field, i8 axis, u8 side, u8 type],
                      u64 propertyOffset
part 2 (properties), per clip, per track: u8 constant; continuous: f32 × (1 or frameCount) × components;
                      stepped: u32 n [f32 t, u64 raw]
part 3 (bones), per clip: as in v2
```

Clip flags: `kClipLoop`, `kClipAdditive`, `kClipRestoreAfter`. `readClips(path, set, ClipLoad)`:
`Metadata` (the former `metadataOnly = true`), `Properties` (server: metadata + properties), `All`.

### 3.3 `.retarget` (stage 5), the `.poselib` pose library (stage 6)

```json
{ "version": 1, "source": "<model id>", "target": "<model id>", "mode": "names" | "humanoid" | "chains",
  "names": {"mixamorig:Hips": "pelvis"},
  "chains": [ {"source": "TentacleA", "target": "Tentacle", "rotation": "relative", "translation": "none", "ik": false} ],
  "hipsScale": "legs", "footIk": true }
```
```json
{ "version": 1, "skeleton": "<model id>",
  "poses": [ {"name": "Guard", "bones": {"Spine": {"t": [x,y,z], "r": [x,y,z,w], "s": [x,y,z]}}} ] }
```
A pose's bones are by name (local transforms), so a pose fits any model with the same names;
`skeleton` is the model it was made on (thumbnails, when the Animation window shows nothing).
The humanoid description and the skeleton's bone chains are in the model's `.meta` (`"humanoid": {...}`, `"chains": [...]`).

### 3.4 Layers in `.animator` and additive clips (stage 7)

```json
{ "version": 1, "parameters": [...], "states": [...], "transitions": [...], "defaultState": "Walk",
  "layers": [ { "name": "UpperBody", "blend": "override", "weight": 1, "weightParameter": "Aim",
                "mask": {"preset": "upperBody", "bones": ["Spine2"], "exclude": ["Neck"]},
                "states": [...], "transitions": [...], "defaultState": "Empty" } ] }
```
Without `layers` the file is as in 0.4. An additive clip: `"additive": true` and optionally
`"additiveReference": {"model": "<model id or .clip>", "clip": "Idle", "time": 0}` (without it: the first frame).

## 4. Addressing entities in a clip

* The component `AnimationTarget { uint64_t id; }` (package, a `Reliable` field with the `kFieldUniqueOnCopy` flag). The editor
  adds it only to track targets (the Animation window on "Add property" for an entity other than `self`).
* A track address: `(target, component, field[, axis])`. The target `self` = the entity the clip plays on; otherwise the entity with that
  `AnimationTarget` id in the entity's `Attachment` tree (at any depth, BFS from the root, the root being the entity
  with the clip). The child index is built once per frame, only when something needs resolving.
* At runtime a missing target = the track is skipped + one warning in the log per (clip, track).
* Editor: when a clip lands on a tree without matching ids, it offers an assignment by `label` (entity name); tracks
  without a target are yellow, and the "Assign target" window picks an entity from the tree (giving it an `AnimationTarget` with the track's id).
* Bones: by name, as before; the importer warns about repeated bone names.

## 5. Playback and systems

* Client: `AnimationSystem` (as before a client `HostSystem`, `forWorld`), rebuilt: a loop over the dense pools of
  `AnimationPlayer` and `Animator` (not over `Model`), entity state in a dense vector with an index remembered at the
  position in the pool. Per entity: motions (clip / tree / machine states) with weights → bones (when the model has a skeleton) and
  properties (when some motion has property tracks). An entity without a skeleton and without properties costs one
  check.
* Server: `AnimationServerSystem` (the former `AnimatorServerSystem`, the name stays as an alias): state machines,
  players' `startTick`, gameplay events of clips, properties computed by the server, the mask of driven fields.
* Blending properties: `Float`/`Vec3`/axis: a weighted average; `Quat`: a weighted sum with sign alignment + normalization
  (nlerp); stepped: the value of the motion with the largest weight. A field present in only some motions: weights normalized over the motions
  that have it (`keep`), or topped up with the value from before the animation (`restore`). The "before the animation" value
  is remembered at the first write.
* Order on the server: C# gameplay → package systems (animation) → `physics.sync + step` → replication.
  On the client: network → C# → package systems (animation) → rendering.

## 6. Network

* Only "which clip / state, from which tick" goes over the network (`AnimationPlayer`, `Animator`).
* Fields driven by a clip: the mask in `MapInstance` (point 2.3); after the clip ends, one send of the final value.
* Bone poses are computed only by the client.
* Blend trees and state machines have a phase computed from `dt` on both sides (the weight depends on parameters, so there is no
  closed formula for the phase from the start tick): the phase at the start of a state is aligned to `startTick`, then both
  sides sum `dt` (the difference is bounded by the difference in steps; "Open issues").

## 7. Previews

1. The edit world: the Animation window's preview session (remembered field values → writing samples → restoring),
   bones through `PoseOverrides`. Leaving the preview: closing the window, a selection change, Play, saving the scene.
   Changes go without `markSceneChanged`, outside `UndoService`.
2. The Animation Preview window: its own `SceneRenderer` (modelled on `VfxPreview`), a preview world with a copy of the model.
3. The inspector (model / `.clip` / `.blendtree`): one shared small preview, plays the clip under the cursor.
4. Play mode: the Animation window shows the state of the selected entity (read-only).

## 8. Stages

| Stage | Scope |
|---|---|
| 0 | investigation, this document, the benchmark (a baseline bone measurement) |
| 1 | `.clip` + `.anim` v3 compilation, `AnimationTarget`, binding, the property system (client + server), blending, `startTick`, the field mask, clip events, C# API, MCP `animation_clip`, tests, measurements |
| 2 | the Animation window (timeline, tracks, dopesheet, curves, recording, events, bone posing), the in-world preview, assigning targets, undo |
| 3 | the Animation Preview window, previews in the inspectors, the play mode view |
| 4 | the correction layer (`base`), extraction, key reduction, smoothing, looping, trimming, tempo, foot contacts |
| 5 | retargeting A/B/C, BVH, two-bone IK, the Retarget window |
| 6 | `IkSolvers.h`, IK and pins, mirror, copy/paste pose, onion skin, trajectories, pose library |
| 7 | additive clips, Animator layers with masks, `SetLayerWeight`, MCP with layers |
| 8 | the C# editor API, MCP `animation_retarget`, documentation, samples, tutorial |

## 9. Open issues

* Phase synchronization of blend trees by markers (`FootL` / `FootR`): the markers are in the clips and in the `.anim` metadata, but
  the phases of a tree's clips are still shared only by normalized time. Proposal: when binding a tree, a phase → phase map between
  clips from consecutive marker pairs (piecewise linear), computed once per tree.
* Test files with a license that allows bundling (Quaternius CC0 characters, CMU mocap) were not downloaded: this session's
  network was not used to download assets. The retargeting and BVH tests use skeletons and files generated in
  code. Proposal: add one CC0 character and a few CMU files (with a license note) to `Samples~`, and a regression test of
  humanoid detection on them.
* Runtime retargeting (a package that transfers a pose to another skeleton during play): out of scope; the IK solvers are
  shared (`IkSolvers.h`).
* An "overlaid" comparison in the Preview window: a second semi-transparent mesh needs a transparent material in the renderer
  for skinned meshes (today: the second motion's skeleton). Proposal: a "ghost" mode in `DrawItem` (alpha + no depth
  write) in me.render.universal, also useful for onion skin.
* The Animation window shows a clip only on the entity selected in the edit world; a preview on many entities at once (e.g.
  all doors with this clip) is not done. Proposal: a list of entities in the preview session in `ClipPreview`.
* Recording fields without a track compares all animatable fields of the entity tree every frame (the editor's cost grows with the number of
  parts). For very large trees (hundreds of parts), proposal: compare only entities touched by the Inspector
  or a gizmo (an edit event from the editor).

* Out of scope for this work (as assumed), for separate tasks: a Timeline / Sequencer (many entities and clips on
  one timeline, cutscenes); clip compression (ACL or similar: today 30/60 Hz samples without compression); material
  parameter overrides as clip tracks (component fields yes, `.mat` parameters no); a runtime IK package
  (the solvers in `IkSolvers.h` are ready; the system and components are missing: look-at, feet on the ground, hands on a weapon).
* Field tracks have a "Computed on" choice in the Animation window (auto / server / clients / both); a field with `SyncMode::None`
  is computed only by clients with "Auto". The choice is per field in the clip, not per entity: two clips on the same field with different
  sides blend on the side that computes both.

* Animator layers and component fields: an override layer blends fields with its weight (a field that lower layers do not
  animate gets the layer's value); fields in an additive layer are overridden too, not added (which field type
  "adds up" (a number yes, a color or asset no) needs a per-field decision). Masks apply only to bones.
* Mask presets (upper body, arms, ...) look for humanoid bones by name at runtime (`detectHumanoid`); the
  humanoid description from the model's `.meta` (the Retarget window) exists only in the editor. Proposal: the model import writes the
  humanoid description next to the skeleton (`.skel` v2); then the presets also work for unusual names.
* Each layer consumes a trigger (`SetTrigger`) separately: two layers waiting for the same trigger will both transition.
  That is simpler and predictable; if a game wanted "first one takes it", a layer order would be needed for consumption.
* An additive layer with a blend tree (not an additive clip): the reference pose is the tree at phase 0 with the weights from
  the moment the motion was first used. When the tree's parameters change, the reference does not change.
* At most 3 layers above the base one (the `AnimatorLayers` component has fixed fields; replication is per field). More layers =
  a second component or an array in a component (replication fields have no arrays).

* Onion skin and trajectories draw the skeleton (lines), not the mesh: a semi-transparent skinned mesh needs the
  "ghost" mode in the renderer (the point above). The pose library thumbnails are a skeleton drawn in ImGui (zero GPU cost);
  rendered thumbnails come together with the "ghost" mode (one `PosePreview` per thumbnail grid).
* The Animation window's pins are window state (not clip state): they disappear when the clip or entity changes. IK aims at the position of
  the chain's end; the end's rotation (a hand flat on a table) stays as it was. Proposal: a "position + rotation" pin mode.
* Mirroring assumes a symmetric rest pose (the left side = the reflection of the right) and the model's YZ plane; center bones
  without a pair mirror their own rotation. Component fields stay unchanged in "Mirror clip" (it is unknown which are "sided").

* `double` fields: a `Float` track writes a `double` when the field has 8 bytes; blending computes in
  `float` (precision is enough for animation, not for positions in large worlds, which the engine does not keep in double anyway).
* Long property clips with sparse keys take more space as samples than as segments (benchmark). Proposal:
  at compile time, a representation chosen per track (segments when keys < 1/8 of frames), together with clip compression.
* A track reaching a slot of a different type (two clips write the same field as `float` and `vec3`) is skipped
  for that entity; the editor should detect this on save (stage 2).

* Server time scale (`Simulation.TimeScale ≠ 1`): clip time computed from ticks does not take the scale into account (both
  sides compute it the same way, so they agree, but the clip does not slow down with the simulation). Proposal: `startTick`
  in simulation time (`simulationTime`) and sending the scale to clients (`serverTimeScale` already exists).
* Phases of blend trees and Animator states computed from `dt` on both sides (point 6): with very long states with
  moving weights the difference can grow to a few frames. Proposal: a periodic phase correction from the server
  (`phase` in `Animator`, sent rarely, `Unreliable`).

## 10. Progress

* Stage 0: done: this document, the benchmark (`animation_bench`) and a baseline bone measurement.
* Stage 1: done: `.clip` (`ClipSource.h`: curves, tangents, Euler with unwrapping, validation, compilation),
  `.anim` v3, `AnimationTarget` + `kFieldUniqueOnCopy`, `PropertyAnimation.h` (slots, binding, blending,
  `writeDirect`), a rebuilt `AnimationSystem` (dense instances, `startTick`, clip events) and
  `AnimationServerSystem`, the mask of driven fields (`MapInstance::setDrivenFields`, `ClientHost::setTransformDriven`),
  C# (`Animation.Play(e, clip)`, `ClipLength(clip)`, `ClipEventTime`, `ClipLoops`, `AnimationTarget`, the
  `AnimationEvent` fields), MCP `animation_clip`, tests (curves, files, blending, addresses, who computes, the network with doors and
  a late joiner, events without duplicates in a loop). Measurements: the 1 ms goal reached (0.86 ms).
  Changes against the plan: `AnimationPlayer.startTime` (next to the start tick): rebasing on a speed change and
  pause; the start fields are `Transient` (a saved game restarts clips); the Euler curve order `x pitch, y yaw,
  z roll`; an empty curve of a bone channel = the value 0 (position, Euler) or 1 (scale); the Animation window always fills
  all curves of a channel with keys from the rest pose.
* Stage 2: done: the Animation window (`AnimationWindow`): a ruler (seconds / frames), scrubbing, a preview loop range,
  zoom (Ctrl+wheel), play / pause / frame ±, speed; the track list as a tree entity → component →
  field, and bones in skeleton order, search, hide / lock / mute, "Add property" (fields of the entity
  and its parts, `Vec3` axes, bones); the dopesheet (box selection, moving, time scaling with Alt,
  copy / paste / duplicate, deleting, snapping to frames); curves (tangents, weights, interpolation, tangent modes,
  fit view, normalization); Record (changes of fields from the Inspector / gizmo, including fields without a track, and bone posing
  become keys), K; events and markers (a lane above the tracks, editing in the side panel); bone posing in
  the scene (bones as solids, a click selects, a gizmo from the scene toolbar); "New clip" adds an `AnimationPlayer` to the entity,
  "Save copy"; missing targets in yellow, "Assign target" and "Assign by name"; a read-only play mode view
  (`AnimationSystem::playing`). The preview in the edit world (`ClipPreview`) through a new editor hook
  `EditorContext::setScenePreview` (it hides preview values in `EditScene::save()` / `saveEntity()`: undo, saving,
  Play, a prefab from an entity). MCP `animation_preview`. The editor self-test (`--self-test undo`): a `.clip` document (Ctrl+Z /
  Ctrl+Y) and a check that the scene after a preview is identical to before it.
  Changes against the plan: changing a previewed field without recording makes it its own value (the scene will save it),
  because otherwise an edit in the Inspector would be lost at the next undo step; bone posing always inserts keys
  (bones have no "own" value in the scene).
* Stage 3: done: the Animation Preview window (`PreviewWindow`, `PosePreview`: its own `SceneRenderer` as in the
  VFX preview): the model on a floor with a grid, orbit, speed, loop, pause / frame, the skeleton on top,
  the root's path and speed (the motion bone: the shallowest with an animated position), a comparison of two motions side by side
  or overlaid, blend tree parameter sliders with weights. Inspector: for models (a new hook
  `EditorPackage::drawAssetInspectorExtras`: the clip list, plays the clip under the cursor, pause without the cursor, double-click →
  the Preview window), `.clip` (a summary, opening in the Animation window, a preview on a chosen model) and `.blendtree`
  (a preview with weight preview parameters): one shared renderer. Play mode: the Animation window shows the clip / state,
  time and weights (client: `AnimationSystem::playing`; server: the clip time and the machine state from `AnimationServerSystem`), with
  a "Follow selection" toggle. The cost of the Preview window: see the benchmark.
  Change against the plan: the "overlaid" mode draws the second motion as a semi-transparent skeleton over the first, not as a
  semi-transparent mesh: the renderer has no transparent material for skinned meshes (two opaque
  meshes in one place would flicker). "Open issues".
* Stage 4: done: the correction layer: `ClipSource::base` (model + an imported clip), tracks with the `additive` /
  `override` mode, a weight, a `from`–`to` range and a `blend` transition; `compileLayered` (`ClipTools.h`) samples the base at the
  clip's rate and applies the tracks; the `.clip` import recompiles the layer when the base's `.anim` is newer (a new import of the file
  keeps the corrections). The model inspector: "Edit (correction layer)", "Extract as clip"; the Animation window:
  layer track settings, bone posing in a layer inserts offsets relative to the base, Tools: key
  reduction with a preview of the key count and error, smoothing, loop repair, trimming and retiming of the loop range,
  foot contacts (`FootL` / `FootR` markers and an optional cosmetic event), "Save as a new clip" (base + layer
  baked and reduced). MCP `animation_clip`: `base`, `op: tool` (reduce, smooth, fixLoop, trim, retime, bake,
  also a model clip → `.clip`). Tests: reimporting the base keeps the corrections, reduction (242 → 11 keys, the pose
  at worst 0.47° and 0.81 cm with a 0.5° tolerance), a loop continuous in value and velocity, trimming / tempo /
  smoothing, foot contacts on a procedural skeleton.
  Decisions: for a bone the base does not move, the layer sets it absolutely (the rest pose is not in the clip);
  key reduction is per curve (tolerance per component), checked every half frame; phase synchronization of blend trees
  by markers: not done ("Open issues").
* Stage 5: done: `IkSolvers.h` (two-bone with a pole, FABRIK, CCD, `rotationBetween`, `boneChain`), `Retarget.h`:
  A a name map (normalization: the prefixes `mixamorig:`, `DEF-`, `ORG-`, `Bip01`, `J_Bip_`, the side `Left`/`_l`/`.L`),
  B humanoid (22 bones, detection for Mixamo, UE Mannequin, Rigify, VRM, CMU BVH; rest poses aligned bone by
  bone by the direction to the next humanoid bone; hip translation scaled by leg length; optional foot IK),
  C chains (a chain's rotation distributed over its length with a different bone count, rotation and translation modes, end IK with
  FABRIK, bones outside chains by name). A `.retarget` profile; the model's humanoid description and chains in its `.meta`
  (`"humanoid"`, `"chains"`). The Retarget window (a source with clips, a target, the mode and tables, saving to the models, a side-by-side
  preview, "Retarget" → `.clip` files with reduced keys). BVH: our own parser (`Bvh.h`; Euler channels in
  the file's order, `End Site` as bones, centimetres → metres, a rest frame `restFrame` in `.meta`), `.bvh`
  as a model in `AssetDatabase`, imported through the me.modelimport.assimp package. MCP `animation_retarget`. Tests (procedural
  skeletons): A-pose ↔ T-pose (arms in the same world pose), hips with legs 2× shorter, foot IK,
  two-bone / FABRIK / CCD, a tentacle chain 6 → 9 (the end rotated by the same 60°, with IK at the source end's position), BVH
  (units, channel order, rest frame, errors). Checked in the editor: BVH → import → chain retarget
  onto a tentacle from Waving Tentacles → preview.
  Decisions (stage 5): the result of retargeting is `.clip` files (not an import setting of the source file): simpler, editable in the
  Animation window, works for clip folders too; BVH with our own parser instead of assimp: full control over channel order
  and units, testable without files from the network.
* Stage 6: done: `PoseTools.h`: left↔right pairs (`mirrorMap`: from the humanoid description, then by
  normalized names, e.g. fingers), `mirrorPose` (the partner's rotation relative to its rest pose, mirrored in the YZ plane,
  applied on the bone's rest pose: works with differently oriented bones on both sides; root motion mirrored), the
  `.poselib` pose library (`capturePose`, `blendPose` with a weight). The Animation window, the "Pose" panel: IK with the move gizmo (2 bones:
  two-bone with the pole in the direction of the current bend, 3–6: FABRIK), pins (a bone stays in place in the world, its chain
  adjusts after every change of another bone; a pin yields when the user moves its own chain), copy pose /
  bones (the selected bone's branch), paste / paste mirrored, mirror pose, mirror clip (every frame mirrored, keys
  reduced, markers and events `Left`/`Right`, `FootL`/`FootR` swap sides), onion skin (skeletons ±N frames),
  the trajectory of a bone with keys (a click → time). Keys from a pose: only bones that changed or already have a
  track; in a correction layer, offsets relative to the base. Each operation is one undo step of the window. The Pose Library window
  (a document with undo / Ctrl+S, a thumbnail grid, add pose / selected bones, insert with a weight, mirrored, rename,
  replace, delete; Create > Animation > Pose Library). MCP `animation_pose` (bones, mirrorPose, mirrorClip, ik,
  move, rotate with pins, insert, capture). `ClipPreview::poseAt` (a clip's samples at another time without moving the preview),
  the preview skeleton refreshed after a model reimport.
  Tests: pairs and mirroring for two naming conventions (every joint at its partner's mirrored position, error 0.00000 m; double mirroring =
  the pose), the library (JSON round trip, blending with a weight, bones outside the pose untouched). Checked in the editor (MCP,
  a procedural glTF mannequin with Mixamo names): hand IK to a point (error 0, bone lengths kept), hips down
  with pinned feet (feet in place, knees bent forward), mirroring a pose and a clip (the hand at the mirrored point),
  saving and inserting library poses.
  Decisions: IK and pins only in the editor (keys in the clip; runtime IK out of scope, the solvers are shared); library poses
  by bone names, not indices (they carry over between models).
* Stage 7: done: additive clips: a `.clip` with `additive` compiles bones as a change relative to a reference pose
  (the first frame or another clip at a given time: `additiveReference`), the `kClipAdditive` flag; `sampleClip` shows
  such a clip on its own on the rest pose, and for a layer it gives the raw changes (`asDelta`); `addPose` / `poseDelta`. The
  Animation window: the Additive toggle (previously disabled) with a choice of reference; poses are edited from keys (the preview without
  conversion into a change). Animator layers: `.animator` gains `layers` (old files unchanged; a layer = a name,
  `blend` override/additive, `weight`, an optional `weightParameter`, a mask `preset`/`bones`/`exclude`, its own states,
  transitions and default state on the shared parameters). The server computes the machines of all layers (gameplay events of
  layers with a weight > 0, field tracks); the state of layers 1..3 goes to clients in the `AnimatorLayers` component (state,
  sequence, start tick like `Animator`; the weight set by the game). Client: the base layer, then each layer in
  turn: an override layer blends the mask's bones (mask bones its clip does not move stay from lower layers; a state without
  a motion, e.g. "Empty", changes nothing), an additive one adds the change (an additive clip or the change of an ordinary clip relative to
  its frame 0). C#: `AnimatorLayers`, `Animation.SetLayerWeight(entity, layer | name, weight)`,
  `GetLayerWeight`, `LayerIndex`, `IsInState(entity, state, layer)`; the export `meAnimationLayerIndex`. The Animator window:
  layer tabs ("+" adds a layer with an "Empty" state), layer settings (blending, weight, weight parameter, a mask with
  presets and bone lists), the live state per layer in play mode. MCP `animation_controller` with `layers`.
  Measurements: `animation-editing-benchmark.md`, stage 7. Tests: the format with layers (old files identical, the limit of 3
  layers), weights (controller, game, parameter), preset masks on a procedural human, compiling and sampling
  additive clips (its own frame, another clip, no reference = an error), the game: walk + upper body attack + breathing
  (server and client events, the hand pose, the leg mask, a bone outside the layer's clip, weight 0). Checked in the editor (MCP,
  the mannequin): a controller with two layers through `animation_controller`, play mode: the legs walk, the right hand waves from
  the layer, the left one stays from the walk, `AnimatorLayers` on the server and on the client.
  Decisions: the layer state is in a separate component (not in `Animator`): animators without layers pay for them neither in memory
  nor in schema; the game's weight overrides the controller's weight (negative = the controller's), the weight parameter multiplies it.
* Stage 8: done: the C# editor API: `MultiEngine.Editor.AnimationClips` (create a clip, keys of bones and of fields of the
  tree's parts, events, reading, key reduction) and `Retargeting` (retargeting models into `.clip`, humanoid detection); one
  native entry point `meAnimationEditorCall` in the package's editor DLL runs the same tools as MCP on the main thread
  (`animation_clip`, `animation_retarget`, ...), so the logic is not duplicated, and errors arrive as
  `InvalidOperationException`. The Animation window: a track menu "Computed on" (the track's side was previously only in the JSON);
  selecting a part of the open clip's tree keeps the window at the root (the lamp's fields record into the door's clip).
  Package samples: **Doors and Lights** (clips from the Animation window: a hinge, a lamp as a part with `AnimationTarget`,
  gameplay events, a sign computed only by clients) and **Retargeted Mocap** (a BVH walk transferred onto the mannequin,
  a `.retarget` profile, a controller with a waving layer and breathing, `SetLayerWeight`); the glTF mannequin and the BVH are generated
  by a script (no license), the clips and the controller were saved by the editor. Package documentation (the Animation window, addressing,
  the network, posing, the correction layer and tools, retargeting, previews, layers, the editor API), the tutorial
  "Your first animation: from a key to the game" (code compiled by the tutorial test), README. Package version
  0.5.0 (me.modelimport.assimp depends on `^0.5.0`). Checked in the editor (MCP): an `[EditorTool]` in a project
  calls `AnimationClips` and `Retargeting` (a clip, tracks, a replaced event, a 22-bone humanoid, `Walk.clip`, an error as an
  exception), importing both samples, compiling their scripts and play mode (door events, waves from the layer, a screenshot).

## 11. Summary

**Done** (stages 0–8, each in a separate commit): `.clip` clips with keys for bones and arbitrary component fields
(addressing parts of a tree through `AnimationTarget`), compilation to `.anim` v3, playback from the start tick with
server and client events, fields computed on both sides with no network traffic; the Animation window (a key sheet, curves,
recording, a preview without changing the scene, a play mode view, bone posing with IK and pins, mirroring, a pose library, onion
skin, trajectories), the Animation Preview window and previews in the Inspector; correction layers and tools for clips from files
and motion capture; retargeting (names, humanoid, chains) with BVH and the Retarget window; additive clips and Animator
layers with masks and weights; the C# API (game: `SetLayerWeight`, layer `IsInState`, `ClipEventTime`, ...; editor:
`AnimationClips`, `Retargeting`), MCP tools, documentation, samples, a tutorial.

**Measurements** (`animation-editing-benchmark.md`): 10,000 entities with 4 field tracks on the client 0.86–0.92 ms per frame
(goal < ~1 ms), the server 0.76–0.83 ms per tick; the bone cost unchanged (1000 characters, one clip: 2.18 ms before, 2.00 ms
after); a clip-driven door 0 B/s while moving (instead of ≈ 800 B/s); the preview 0.03–0.05 ms of CPU per render and 0 when
hidden; an override layer ≈ 1 µs, an additive one ≈ 2 µs per character with 60 bones.

**Deviations from the plan**: retargeting works offline into `.clip` files (not as an import setting); BVH has its own
parser (not assimp); mask presets look for humanoid bones by name at runtime (the description from `.meta` is in the editor);
the layer state is in a separate `AnimatorLayers` component (animators without layers pay nothing); licensed test files
(CC0, CMU) were not downloaded: tests and samples use a skeleton, model and motion generated by code.

**Open issues**: point 9.
