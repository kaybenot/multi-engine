# Changelog

Every release of Multi Engine, newest first. The release workflow (`.github/workflows/release.yml`) writes a
section from the titles of the pull requests merged since the previous release; see
[releases](docs/design/releases.md).

## [0.11.6] - 2027-01-02

- Leaves that let every ray pass cost the light's rays nothing (#305)
- Even pictures without a frame limit on Windows, with and without vertical sync (#306)

## [0.11.5] - 2027-01-02

- Panes no longer flash white when one pixel has no normal (#298)
- Build games for browsers with nothing but the downloaded engine (#300)
- Start Steam before the window so its overlay works, and give runtime meshes better mixed ids (#297)
- Smoother frames for a game that hosts: server on its own thread without waits, cheaper replication, optimized scripts (#299)
- Borderless games show their picture again after a quick Alt+Tab; windows keep their frame on the screen (#303)

## [0.11.4] - 2027-01-01

- Parked vehicles and other resting objects no longer load the network and the processor (#294)
- Things moved by the server stay smooth after a hitch (#296)

## [0.11.3] - 2027-01-01

- Games start from any folder, and say why when they cannot start (#292)

## [0.11.2] - 2026-12-30

- Walking is smooth on Windows: uploads no longer make pictures reach the display in pairs (#289)
- No more bright balls of fog when a lamp is switched on near headlights (#290)

## [0.11.1] - 2026-12-30

- Skin and layered materials no longer get each other's shader in a project with both (#283)
- Games can read and change every value of a quality level (#282)
- Fix dark patches that jumped in the fog around far trees (#286)
- Shorter frames: fewer texture reads in TAA, bloom, ambient occlusion and reflections (#278)
- Walking is smooth when frames are uneven: the camera no longer trails the character by a frame (#281)
- Stop the picture flickering when neon signs leave it (#287)
- Games show the engine's logo: new license and a start screen the game can make its own (#279)
- Packages with C++ code must be built again for this version (package ABI 136) (#288)
- Reliefs from height maps: parallax occlusion mapping with silhouettes (#280)
- F3 shows what every effect takes on the graphics card, and its numbers add up (#285)

## [0.11.0] - 2026-12-29

Cheaper global illumination, smoother frames in worlds that are built while you play, cleaner pictures at night, and Steam and Discord.

**Light**

- Surface cache: five quality levels, about 0.8 ms cheaper for the same picture (RTX 3070, 1440p), and two new levels below. Shaded sides of pillars no longer turn black while the camera turns (#262)
- Ray traced light is cheaper in detailed buildings: still objects share structures (#215)
- Light probes are asked once for the whole screen: faster with Deferred and Clustered Forward (#273)
- Prefabs with baked light can move, and light probes keep in step with a day that passes quickly. Lighting of moving prefabs is still being improved: with many of them, new light can arrive late (#268, #274)
- No dark dots, black lines and streaks at edges and behind headlights, with every live method of global illumination (#271)

**Picture**

- Reflections on wet roads at night are soft and steady with both render paths. Screen-space reflections have quality levels, also for players (#270)
- Clean reflections in glass, and film grain that is even in the dark (#267)
- Bloom stays steady with temporal anti-aliasing (#269, #277)
- No white smears over lists and checkboxes with a border and slightly rounded corners in Windows builds on big screens (#276)

**Smoothness**

- Meshes and textures made while playing no longer wait for the graphics card (#272)
- New ground under a car or a character no longer holds up the tick (#275)

**Games and tools**

- Steam and Discord: a game's status, Join buttons, and co-op over Steam's network without open ports, in three packages that are off by default. Tested with stand-ins for both platforms so far, not yet with the real ones (#258)
- A game's own icon: one picture for every build (#266)
- Editors that AI assistants forget in the background close themselves and keep unsaved changes (#265)
- Fixed a crash when a game with masked UI closes (#264)

**When you update a project**

- Packages with C++ code must be built again (package ABI 133).
- Projects keep the look of their surface cache: the old Very Low is now called Medium, Low is High, High is Very High. In C#, `SurfaceCacheQuality.VeryLow` and `Low` are now cheaper levels; use `Medium` for the old Very Low, also for a choice your game saved for its players.
- Scenes with bloom and temporal anti-aliasing look different: bright signs and lamps get about the glow they have without anti-aliasing. Check the strength of your bloom. The steady glow costs about 0.25 ms (RTX 3070, 1440p).
- With Clustered Forward, screen-space reflections show on rough surfaces again and cost about 0.3 to 0.7 ms more on High (RTX 3070, 1440p). Low is cheaper.
- Steam sign-in (`me.auth.steam`) now switches on the package `me.steam`. Its old settings keep working.

## [0.10.1] - 2026-12-28

- A switch on every light for its lens flare (#254)
- Particles are drawn on Mesa's CPU graphics driver when no effect needs a depth prepass (#255)
- Light in a moving car no longer flashes, with every way of global illumination (#257)
- No bright patches in the air around lamps, no streaks behind them (#256)
- Dark rooms no longer flicker after a change of scene with ray traced light or surface cache (#260)
- Fog no longer drifts into a moving car as bright streaks, and every light has its own strength in the fog (#259)
- Reflections in moving cars no longer show streaks of the road ahead (#261)

## [0.10.0] - 2026-12-27

Realistic rendering: global illumination without a bake, HDR, sharper textures within a memory limit, calmer pictures and smoother frames.

**Light**

- Global illumination in four ways, chosen by the map, the quality level or the player: baked, screen space, surface cache (new) or ray traced. The surface cache also runs on cards without ray tracing units; its new quality Very Low is the default (#182, #185, #200, #214, #222, #229, #231, #232, #234)
- Screen-space global illumination: right brightness, steady while the camera moves and after it stops, cheaper Medium and High. The High of 0.9.1 is now called Ultra (#186, #191, #204, #212, #227, #228, #235, #241)
- Ray traced light is cheaper and closer to the truth in the shade. It is marked as experimental: dark halls can come out too dark, and leaves flicker while the camera turns (#208, #224, #233, #237, #244)
- Ambient occlusion also works beside the surface cache and ray traced light (#203)
- Light shines through curtains and leaves with every live method; glass and smoke take the light of the place they stand in (#209, #243)
- Light probes: right light on curtains and leaves, no colored blotches in dark rooms, faster in generated worlds (#170, #236, #242)
- Fog is lit by its surroundings: clear shade, visible sunbeams with volumetric fog (#220)
- The sun no longer shines past thin doors, no bright lines in the shadows of lamps, the sky's light follows a switch from day to night at once (#199, #211, #225)
- Reflection probes show a new bake at once; live ones cost less CPU time (#190)
- Screen-space reflections of rough surfaces have the right strength and do not flicker; cheaper with Deferred (#217, #223, #251)

**Picture**

- HDR on the display: HDR10 and scRGB with calibration by the player (#177, #189)
- Texture streaming: sharp textures only where they are seen, within a memory limit (#176, #202)
- Lens flares and cheap light shafts as volume effects (#178)
- Depth of field rewritten: no grain, clean edges, several times fewer samples, automatic focus (#201, #207, #210, #213, #218, #226, #230)
- Motion blur that looks the same at every frame rate (#218, #230, #238)
- Plants keep their density from far away (#197)
- Curtains and leaves no longer show what is behind them (#196)
- No diagonal stripes with DLSS and FSR, no flashes of thin details with TAA (#219, #246)

**Smoothness and speed**

- Even frames without V-Sync and a shorter delay between input and picture (#192, #240, #245)
- XeSS and FSR Frame Generation keep an even pace on a busy graphics card. FSR can still be a little uneven (#239, #248, #249)
- Hidden surfaces are not lit, lamp shadows are cheaper, Deferred lights leaves and curtains once per pixel, simple scenes use smaller shaders (#169, #175, #198, #216)
- Frame time graphs: where a frame's time goes on the CPU and the GPU (#247)

**Games and tools**

- Loading screens: a game's own picture, also from code without a change of map, moving while a map loads (#181, #184)
- Blend shapes for faces: import, Inspector, C#, clips and Animation Studio (#180)
- Anti-aliasing and render path can be changed while playing (#193)
- Starting settings for new projects, chosen by the kind of game (#250)
- AI assistants see what the engine can do (`engine_features`), and `material_create` works without a shader again (#188, #194)

**When you update a project**

- Packages with C++ code must be built again (package ABI 123).
- Models are imported once more, which takes a while in a large project.
- Baked light probes still load; bake them again for the better light.
- A quality level with screen-space global illumination on High gets the new, cheaper High. Ultra is the old one.
- With Clustered Forward, screen-space reflections fade out on rough surfaces (smoothness below 0.5). Deferred keeps them.
- Motion blur is longer at high frame rates. *Made For (FPS)* 0 gives the old length.
- Projects with FSR are asked to download its libraries again; until then FSR works as before.

## [0.9.1] - 2026-12-26

- Light baking: plants and things along curves shade and reflect light (#156)
- Adaptive light probes: closer where they are needed, loaded around the camera, following the time of day. Light probes baked with 0.9.0 must be baked again (new file format) (#157)
- Light for generated worlds: probes worked out in the game, and prefabs with their own bake (#159)
- Patterns of lights: cookies and IES profiles of real lamps (#161)
- Live light: light and reflections from ray tracing, without a bake (#160)
- Fix texture formats in deferred lighting and screen-space GI, cleaner light probes by default (#164)
- Shadows are cheaper: opaque casters read only what moves a vertex (#165)
- Frame rate limit in Project Settings and from C# (#166)

## [0.9.0] - 2026-12-25

- Collision shapes of meshes made in the background (#135)
- New projects start with a sun, a sky and ready-made looks (#139)
- Free meshes and collision shapes that nothing uses any more (#133)
- Make meshes and collision shapes from C# without files (#134)
- Objects that stand still cost less CPU time per frame (#136)
- Plants and grass from C# without a terrain, and simplified copies of meshes made in code (#138)
- Smooth seams between ground meshes and terrains (#140)
- Compressed textures and HDR panoramas (#141)
- Ray tracing on the GPU and a path tracer for light baking (#142)
- One place decides where surfaces take their surrounding light from, light modes and marks for baking (#143)
- Materials with occlusion, roughness, metallic and emission maps, connected by the model import (#144)
- Reflection probes: shiny surfaces reflect the room they are in (#146)
- Light baking: the scene of a map, denoising, glowing surfaces as lights (#151)
- DLSS, FSR and XeSS upscaling, and frame generation (#137)
- Fix bumps of normal maps lit from the wrong side on terrains and Triplanar nodes (#158)
- Lightmaps: baked light for still objects, with day and night (#150)
- Light probes: moving objects, fog and particles take the light of the place they are in (#152)
- Material types: skin, leaves, clear coat, cloth and glass (#153)
- Decals: pictures on any surface, from the editor and C# (#154)
- Ground meshes blend layers of textures (Layered Lit) (#155)

## [0.8.1] - 2026-12-25

- Plain fog no longer uses more memory every frame (#145)

## [0.8.0] - 2026-12-24

- Faster pull request checks: compiler caches that last, tests in parallel (#92)
- Models are drawn with fewer triangles when they are far away (#95)
- Curves: one type and one editor for components, effects and terrain graphs (#93)
- Forests, grass and wind on terrains of any size (me.vegetation) (#104)
- Show a ragdoll's planned bodies and joints in the Scene view (#97)
- Dedicated server image for ARM servers (#96)
- Audio: acoustic probes placed by hand and baked reflections for sounds that never move (#98)
- Hit capsules set in the rig and drawn in the editor (#99)
- In-game screens: touch, and objects in front of them block the pointer (#102)
- Games in browsers cull on the GPU, and entities can have textures of their own (#101)
- Deferred rendering: MSAA, and screen effects that reuse the G-buffer (#100)
- Snapshot budgets that follow each player's connection, simplified far crowds (CrowdMember) (#105)
- Splines with Bézier handles and other kinds, for rails, roads and rivers (#106)
- Endless worlds: terrain graphs make the ground around players while playing (#107)
- Audio Designer: automation, modulation and sound graph curves with the engine's curve editor (#108)
- Every editor window is a class of its own (#109)
- Games can dig, raise and paint the ground while playing, and only the changes are saved (#110)
- Navigation follows ground made or dug while playing (#112)
- Positions are exact hundreds of kilometers from the origin (#113)
- Place, bend and move things along a curve (#111)
- Existing build folders get exact physics positions too (#115)
- Animation Studio's curves use the shared curve editor (#116)
- Acoustic probes along the navigation mesh (#120)
- In-game screens are pressed where they are seen, also with scrolling or bent materials (#117)
- Jolt Physics 5.7: fixes a rare memory error in the physics threads (#114)
- Particles and navigation stay exact hundreds of kilometers from the origin (#121)
- Crowds appear over several ticks, component priority in C#, a hint for costly [Sync] floats (#119)
- Animation: exact bone hits across clip changes, fewer poses out of view, clips compressed in memory (#118)
- Shadows skip what the sun cannot see, terrain behind hills is not drawn (#122)
- Browser games: half the download, and content downloaded per map (#123)
- Browser games can use several processor cores where the web server allows it (#125)
- Fixes from a review of the runtime: saves, networking, projectiles, database queries, streaming (#126)
- The editor tells you and AI assistants about newer engine releases (#124)
- Fixes from the second part of the runtime review: vehicles, navigation, soft bodies, water, game UI, WebGPU (#129)
- Fixes from using the engine on a real PC: terrain graphs in play mode, soft bodies, samples (#128)
- Editor asks before unsaved windows are lost, more undo steps, stricter AI tools (#127)
- Unsaved changes in every editor window survive a crash (#130)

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
