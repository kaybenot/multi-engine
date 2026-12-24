# Changelog

Every release of Multi Engine, newest first. The release workflow (`.github/workflows/release.yml`) writes a
section from the titles of the pull requests merged since the previous release; see
[releases](docs/design/releases.md).

## [0.7.0] - 2026-12-24

- Net.IsHost: tell the host from friends in co-op, and let only the host pause by default (#45)
- IPv6 for servers and host co-op, joining tried through simulated routers (#47)
- Engine limits are settings: friends in co-op, tick rate, world size and more (#46)
- Find the router behind a VPN, stop dropping packets on good connections, fix local Windows builds (#49)
- Add a Docker image with the dedicated server (#52)
- Fix the C# server in releases and say when the .NET SDK is missing (#50)
- Fix publishing and installing packages from the registry (#56)
- Sound in browser games, and the packages' C# API in Web builds (#55)
- Ragdolls from a model's rig, and joint motors that hold a pose (#53)
- Deferred rendering on a real GPU: GPU culling for the G-buffer, first-frame crash fixed (#58)
- Online split screen: a connection, account and world per person on the screen (#59)
- Fix an editor crash when a preview window closes, and small editor UI bugs (#60)
- Run the tests with sanitizers in CI and fix what they find (#54)
- Mesh arena: one multi-draw covers different meshes (#61)
- SSGI: the sky no longer lights closed rooms as if they were open (#62)
- Logo, editor icon and README banner (#70)
- Shared curve view for the Animation window, NavLink ends and bones as scene tools (#67)
- Game UI: soft and image masks, the pointer on any mesh, UI textures drawn less often (#68)
- Editor: no freeze when its window gets focus back (#71)
- Rack and pinion joints, ragdolls of single limbs, and characters that catch a push with steps (#64)
- Move the engine and games to .NET 11 and C# 15 (#51)
- Revoke leaked signing keys of packages (#66)
- Cameras can draw with less than the game's quality level (cheaper mirrors, monitors and minimaps) (#72)
- Reflections per sound, and baked acoustics that load around the listener (#63)
- Touch controls (on-screen sticks and buttons) and gamepad rumble (#65)
- Occlusion culling and local light shadows on the GPU (#74)
- GPU culling draws in the same order on every run (#77)
- Events, Input Actions, Instances and History as panel classes; material_create uses Standard Lit (#73)
- Fix lost echoes when a sound takes another one's reflection slot (#78)
- One draw call for many materials and for animated characters (#76)
- Physics: fast bodies, conveyor belts, one-way platforms, collision events and queries with every hit (#79)
- Physics: cylinders, cones, hulls and planes, and several colliders on one body (#82)
- Show Polish letters in the editor on every Linux distribution (#80)
- Physics: joints on a path (carts, lifts, cable cars), spline curves and more joint options (#81)
- Vehicles: cars and trucks that players drive over the network (#84)
- Physics: motorcycles and tracked vehicles (#86)
- Physics: cloth, ropes, jelly and balloons (soft bodies) (#83)
- Audio Designer: make a note clip from the Notes tab (#87)
- Terrain: worlds of any number of terrains, streamed around players (#85)
- Fix animated materials standing still in the Game view and in built games (#90)
- Game builds without the name and FPS in the corner, steadier GPU times (#88)
- Editor: choose the interface and code fonts in Preferences (#89)
- Audio Designer in windows: a playable keyboard, effect graphs per sound and event, sounds generated from nodes (#91)
- Reversed camera depth: surfaces tens of kilometers away keep their order (#94)

## [0.6.0] - 2026-12-21

- Add render textures and split screen (#20)
- Prefab instances and nested prefabs (#22)
- Add physics joints (hinge, slider, fixed, point, distance) (#24)
- Harden networking: client limits, encryption, hitscan lag compensation, router port mapping (#23)
- Game UI stage 2: localization, rich text, multi-line fields, animations, virtualized lists (#25)
- Faster local builds: precompiled header, lighter JSON headers, skip unchanged build steps (#27)
- Pack game build content into compressed .mepak files (#21)
- Add the MIT license and third-party notices (#29)
- Animation stage 3: hit capsules on bones, foot placement, pose LOD, clip compression (#37)
- Host co-op over the internet: join codes, hole punching and a relay (#33)
- Crowd replication: numeric differences, component priorities, send rate by distance (#32)
- Audio stage 3: acoustics from meshes, baked probes and pathing, convolution reverb, nested events, sound banks (#39)
- Physics: cone, six-DOF, gear and pulley joints, several joints on one body (#36)
- Local players with a gamepad each, touch input, UI per split-screen part (#31)
- Fix the baked convolution reverb with probes of a lower ambisonic order (#41)
- Games in a browser: Web builds with C# (.NET 10 WebAssembly), WebGPU and WebSocket (#43)
- GPU culling, GPU light assignment, Shader Graph subgraphs and per-entity material values (#42)
- Package registry, signed packages and a deferred render path (#40)
- UI stage 3: shaped masks, UI in render textures, animation timeline (#38)
- Host co-op stage 2: stable guest accounts, co-op in single-player games, local server loops (#35)
- Editor stage 3: graph editors on NodeCanvas, scene tool palette, VFX shaders in me.vfx (#34)
- Editor and tests on Linux and macOS (#30)
- Replace the editor's project hub with a start screen pointing to Multi Engine Hub (#44)

## [0.5.0] - 2026-12-20

- Animation Studio: design and stage 1 (rigs, joint limits) (#8)
- Animation Studio: the studio workspace, rig editing and posing (#10)
- Fix the release script failing to open the first release pull request (#11)
- Animation Studio: curves, timing and the pose library (#12)
- Tell AI assistants in new projects where the engine source is (#13)
- Animation Studio: imported animations become Studio clips; clip regions (#15)
- Animation Studio: inertialized transitions and entry variants (#16)
- Animation Studio: onion skin, motion trails, foot roll, look-at, props and IK channels (#17)
- Audio workstation: effects, modulation, music, instruments, export and baking (me.audio 0.5) (#18)
- Animation Studio: sequences, exit poses, root motion, C# editor API, sample and tutorial (#19)

## [0.4.0] - 2026-12-20

- First release published by the release workflow: the engine for Windows and Linux as GitHub Release archives
  with `engine-release.json`, the manifest the Multi Engine Hub reads.
