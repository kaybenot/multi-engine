# Changelog

Every release of Multi Engine, newest first. The release workflow (`.github/workflows/release.yml`) writes a
section from the titles of the pull requests merged since the previous release; see
[releases](docs/design/releases.md).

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
