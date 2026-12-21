# Changelog

Every release of Multi Engine, newest first. The release workflow (`.github/workflows/release.yml`) writes a
section from the titles of the pull requests merged since the previous release; see
[releases](docs/design/releases.md).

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
