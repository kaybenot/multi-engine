# Roadmap

What is planned next, roughly in order. Larger items get a design note in [docs/design](docs/design) before work starts.

1. **Host co-op, stage 2.** The first version is in (`Session.OpenToNetwork`: the local server gets a second ENet transport next to the in-memory network). Next: stable accounts for friends, co-op in single-player games, NAT traversal, the local server on its own thread and a server tick right after the player's commands in action games (see [design/singleplayer.md](docs/design/singleplayer.md), section 8).
2. **Linux and macOS.** The editor on Linux (the code is ready; tests and file dialogs are missing), macOS game builds through MoltenVK on a Mac, a ready Docker image with the server.
3. **More physics.** More joint types (cone and six-degrees-of-freedom joints for ragdolls, gears, pulleys) and several joints on one body.
4. **Graphics.** GPU culling of the camera view and shadows with multi-draw indirect, light-to-cluster assignment on the GPU (compute) for very many lights, textures from model files on import, subgraphs in Shader Graph, per-entity material values (a component).
5. **Cameras and input, stage 2.** Touch input and several gamepads on one client (one per local player of a split screen). Cameras rendering to textures and screen regions are done ([design/render-targets.md](docs/design/render-targets.md)); left: drawing a render texture camera less often than every frame, the game's UI per part of the screen.
6. **Animation, stage 3.** Layers with bone masks, an IK package, humanoid and retargeting, hit capsules on bones (see [Skeletal animation](docs/engine-guide.md#skeletal-animation)).
7. **Editor, stage 3.** The Animator and the Audio Designer share the `AssetDocument` (undo, Ctrl+S, a prompt on close); Shader Graph, Terrain Graph, VFX Graph and the UI Builder still have their own. The Animator on the shared `NodeCanvas` and the same shortcuts in VFX Graph, one scene-view tool palette (terrain sculpting, modeler, splines). VFX particles as a full renderer extension (today the renderer simulates them).
8. **Security.** Per-player RPC and upload limits with strikes and a kick, and encrypted connections with a server key, are in. Lag compensation for hitscan (`History.Raycast`) and router port mapping for host co-op (NAT-PMP, UPnP) are in too. Next: UDP hole punching through a rendezvous service, a relay, and the host's public address in the C# API (see [design/network-security.md](docs/design/network-security.md)).
9. **Crowd optimisations.** Deltas of numeric values against acknowledged ones, priorities per component type, send rate depending on distance.
10. **Packages.** A public package registry (one page with a list), signing package libraries, further render pipelines as separate packages (e.g. deferred).
11. **Audio, stage 3.** Acoustic geometry from model meshes, baked probes and Steam Audio pathing, convolution reverb, effects on event tracks (filters, reverb), nested instruments, banks in game builds.
12. **UI, stage 3.** Stage 2 is in (animations, virtualised lists, multi-line text fields, rich text, localisation by keys: see [design/game-ui-stage2.md](docs/design/game-ui-stage2.md)). Next: UI rendered to textures in the world (in-game screens), arbitrarily shaped masks, a timeline for animations in the UI Builder.

## Recently changed

Changes after the engine review:

- **Angles and rotations over the network.** `Transform.Rotation` is a quaternion (sent together with the position as 32-bit "smallest three", interpolated by slerp from the same moment as the position); `Yaw` / `Pitch` / `Roll` / `Forward` / `LookAt` work as before. `[Angle]` fields wrap into their range instead of clamping. Old scenes and prefabs (versions 1–2) are converted on load. A character faces where it walks.
- **Translations in domains.** Every package translates its texts with its own file, so it never changes the editor's texts (e.g. "Edit" in a graph and the Edit menu).
- **A renderer without hard dependencies.** Terrain, water and effects are renderer extensions (`RendererExtension`); each of these packages can be disabled.
- **Attaching entities and multi-entity prefabs** (`Attachment`, see "Prefabs" in the engine guide and the editor manual).
- **Prefab instances and nested prefabs.** Placed prefabs stay linked: a change to a prefab reaches every instance in scenes and other prefabs, except overrides (revert / apply in the inspector). Prefabs open in the Scene view and can contain other prefabs (see [design/nested-prefabs.md](docs/design/nested-prefabs.md)).
- **C# API.** `World.Query<A>` / `<A, B>` / `<A, B, C>` without allocations (the loop may change the world), `World.GetSingleton<T>()`, `ClientNet.OwnCharacter`, `ServerNet.CharacterOf`, `Color32` for colours, real enums (`Collider.Shape`, `RigidBody.Motion`, `AreaLight.Shape`), typed names `InputActions.Player.Jump` and `MapNames.<map>`.
- **Editor.** The Window menu in categories (including package and C# windows), a shared asset document in the Animator and the Audio Designer, 3D Object: sphere, plane, cylinder, capsule. Multi-selection of entities works (Ctrl / Shift + click in the Hierarchy).
- **Tutorials checked at build time.** `build.bat test` compiles the tutorials' code as a game project with the generator and the analyzer (`tests/TutorialSnippets`).
