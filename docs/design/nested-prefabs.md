# Prefab instances and nested prefabs

Status: first version (December 2026). Code: `core/include/me/assets/PrefabInstances.h`, `editor/src/PrefabEditing.cpp`, tests in `tests/prefab_tests.cpp`.

## Decision

Entities placed from a prefab stay **linked** to it. A change to the prefab reaches every instance in every scene and in every other prefab (nested prefabs), except the values an instance changed itself (its **overrides**). Prefabs can contain instances of other prefabs, at any depth, and a prefab whose root is an instance of another prefab is a variant of it.

Scenes stay self-contained: an instance's entities are still stored in full. The link is editor data next to the entity's folder, and the editor (and the game build) rewrite the stored entities when a prefab changes. The game, the dedicated server, the streaming cells and `World.Instantiate` read scenes and prefabs exactly as before.

## Approaches considered

1. **Resolve at load time** (the scene stores a reference to the prefab plus a delta; every loader expands it). True propagation with small files, but every reader of scenes (server maps, streaming cells, client static entities, shader warm-up, saved games, older engines) would have to expand prefabs, prefab files would have to be shipped and read before any scene, and a missing prefab would break a level. Rejected for now.
2. **Baked copies with a link, kept up to date by the editor** (chosen). Nothing changes at run time; the cost is that a scene file on disk can be older than its prefabs until the editor or a build touches it. The editor follows every prefab change it sees, also changes made outside it (git, an AI assistant), and a game build brings the copies it packs up to date.
3. **Explicit override tracking** (every edit records which field it touched). Edits come from many places (inspector, gizmo, MCP tools, C# editor code, packages), so this would miss some. Overrides are worked out by comparing instead.

## The design

**Link** (`entity["editor"]["prefab"]`): the prefab's asset id, the entity's stored id inside the prefab file (`source`), the id of the instance's root in this file (`instance`), and lists: `overrides` (`"Component.field"`), `added` and `removed` components, and on the root `removedParts` (prefab entities deleted from this instance). Older files with `"prefab": "<id>"` (a copy) still load as plain entities that remember their prefab.

**Overrides by comparison.** `updatePrefabOverrides` compares every instance entity with its prefab entity and writes the lists. Numbers compare with float precision (a file's `0.1` equals a float field's `0.1f`), the editor reads prefabs with every field of its known components (`EditorApp::normalizePrefab`) so both sides spell the same fields. Where an entity stands is never an override when it is the root (placed in the scene) or hangs on another entity (`Attachment` puts it there). `Attachment.parent` is compared after mapping the prefab's stored ids to the instance's entities. `EditScene::save()` refreshes the lists every time, so the scene file, the undo steps, the recovery copy and play mode always carry the right ones.

**Sync.** `syncPrefabInstances` rebuilds every instance from its prefab's current content: the prefab's components, minus the removed ones, plus the added ones and the overridden fields, keeping the root's position and rotation and re-pointing `Attachment.parent` to the instance's entities. Parts the prefab gained are created (with free ids, in the root's folder), parts it lost are deleted and what the scene hung on them moves to the instance's root. It uses the lists stored in the file, never a fresh comparison, so the order is always: lists against the old prefab, then the new prefab.

**Nesting.** `PrefabLibrary` reads prefab files and resolves them: nested instances brought up to date, entities without a stored id given stable ones (old one-entity prefabs). It detects loops (a prefab that contains itself returns nothing at that level) and answers `nests(outer, inner)`, which the editor uses to refuse placing a prefab into itself. When an instance of a prefab is placed in a scene, its entities link to that prefab only; the links to prefabs nested inside it live in the prefab file. A change to a nested prefab therefore travels file by file: the prefabs that nest it are rewritten first, then the scenes.

**In the editor.**

- Placing a prefab (drag, Place in scene, `scene_create_entity(asset=...)`) creates a linked instance. **Create Prefab** turns the entities into an instance of the new prefab; instances of other prefabs among them stay linked inside it.
- **Open in Scene view** edits a prefab like a scene (parts, other prefabs placed into it). The root is written first when it is saved.
- A prefab saved in the inspector or in the Scene view, a value applied to it, or a prefab file that changed on disk (checked every 1.5 s) calls `prefabsChanged`: the open scene is updated in memory (an undo step; a scene with no other changes is saved), then every `.prefab`, `.scene` and `.cell` under Assets/ that mentions the prefab's id, nested prefabs first. **Assets → Update Prefab Instances** (MCP `prefab_update_instances`) does all of them.
- Opening a scene brings its instances up to date (the scene is then unsaved).
- The inspector shows the instance, its overrides (revert / apply each, revert all / apply all), unpack, and marks overridden fields (right-click: revert, apply to prefab). Revert edits the lists and syncs; apply writes the value into the prefab file (into the nested link's overrides when that prefab entity is itself a nested instance) and propagates.
- Duplicating an instance's root makes another instance with the same overrides and all its parts; a copied part is a plain entity.

**Game builds.** `copyContent` syncs every scene, cell and prefab it copies against the project's prefab files, so a build is right even when a prefab changed where the editor did not see it.

## Stages

1. Core: links, comparison, sync, library with nesting, tests. Done.
2. Editor: following changes, inspector, prefab editing in the Scene view, build step, MCP tool. Done.
3. Later: see open questions.

## Open questions

- **Streaming maps.** A cell is updated on its own (`partial`): fields follow, lost parts are deleted, but a part the prefab gained is not created in a cell file, because the instance's other parts may lie in other cells. Opening the whole map in the editor (no region) creates them. A map edited with a region behaves like a cell.
- **Entities added to an instance** (a plain entity attached to an instance part) stay in the scene but cannot be applied to the prefab yet. Applying a deleted part (removing it from the prefab) is not offered either; only revert.
- **Links between entities** in other fields than `Attachment.parent` (an entity id stored in a game component) are compared as plain numbers.
- `EditorScene.Instantiate` in C# editor code and `World.Instantiate` in play mode still create unlinked copies.
- An older editor reading a scene with links drops them on save (the entities become copies).

## What changed during implementation

- The prefab inspector used to write back only the root entity of a multi-entity prefab, dropping its parts. It now keeps the whole file and changes only the root's components.
- Attached parts carry their world position in the scene (the editor computes it from the parent), so where an attached entity stands had to be excluded from the comparison like the root's.
