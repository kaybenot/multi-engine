# Lean pipelines

Release 0.9.0 brought light probes, lightmaps, decals, light patterns and new material types, and scenes that use none of them
became 2 to 10 % slower on the graphics card. This note says why, and how a view stops paying for what it does not have.

## The problem (measured)

GPU time per frame on an RTX 3070, 1920x1080, before those features, in 0.9.0, and with their code compiled out:

| | before | 0.9.0 | compiled out |
|---|---|---|---|
| interior, forward: total | 1.352 ms | 1.463 ms | 1.370 ms |
| forest, forward: total | 1.901 ms | 2.083 ms | 2.023 ms |
| interior, deferred: the lighting pass | 0.417 ms | 0.551 ms | 0.444 ms |
| forest, deferred: the lighting pass | 0.261 ms | 0.366 ms | 0.278 ms |

(The rest of the forest's forward time was a vertex attribute the shadow pass read for nothing; that is fixed apart from this.)

Every feature was already behind a question to the frame data (`meProbesOn()`, `meHasDecals()`, ...), so its code did not run.
But a graphics card gives a shader registers for the longest way through it, taken or not. More registers per pixel mean fewer
pixels in flight, and fewer that can hide the wait for textures. One feature taken out alone wins little; together they do.

What a compiler makes of the shaders can be read without a card: Mesa's RADV compiles for any AMD card
(`RADV_FORCE_FAMILY=navi21`, `VK_KHR_pipeline_executable_properties`). Vector registers, instructions and estimated latency of
the shaders with all of the code and with none of it:

| | registers | instructions | latency |
|---|---|---|---|
| forward, the default material | 128 → 80 | 12414 → 4955 | 106800 → 34874 |
| G-buffer | 56 → 24 | 516 → 76 | 10906 → 216 |
| deferred lighting | 128 → 96 | 12043 → 5106 | 97391 → 35780 |
| screen-space GI, trace | 128 → 128 | 3565 → 2337 | 21928 → 7844 |
| fog, light | 72 → 56 | 3103 → 1460 | 23980 → 8679 |
| terrain | 128 → 128 | 13142 → 8646 | 104421 → 51206 |
| grass | 128 → 80 | 9079 → 4992 | 81805 → 35235 |
| water | 128 → 96 | 6841 → 2647 | 104936 → 13509 |

The estimate counts all the code as if it ran, so it says more about size than about time; the registers are what matters.

## Decision

- **One shader, two pipelines or more.** The features are specialization constants of the shader library, on by default
  (`meUsesProbes`, `meUsesLightRecords`, `meUsesDecals`, `meUsesLightPatterns`, `meUsesReflectionProbes` in `me_core.slang`).
  A **lean** pipeline is made from the same SPIR-V with those switched off that a view has none of. The driver then drops their
  code. Nothing is compiled twice when a game is built, and shader graphs of games get it without being touched.
- **The full pipeline is always there and always right.** It is made, warmed up and recorded as before. A lean one is only a
  faster way to the same picture: it is used when it is ready, never waited for.
- **By what the view has, not all or nothing.** A game that uses decals but no probes still wins most (forward: 80 registers
  with only light patterns, 96 with only decals or only lightmaps, 128 with only light probes). Shaders are only told about
  features they have code of, so the G-buffer has one lean form (without decals), an unlit material none.

## Approaches considered

| | Why not |
|---|---|
| Fewer registers in the features' own code | tried first: each is one more path next to the others, and the longest one counts. It helps a scene that uses them, and stays worth doing |
| Variants compiled by Slang (defines), like the material types | twice the shaders to build and to ship, up to 32 times with every combination; graphs of games would have to be compiled again |
| Specialization values in the pipeline description of the RHI | every backend, the pipeline key and the cache would have to know them. Changing the words of the SPIR-V is what the shadow passes do already (`meDepthOnly`), and the key follows from the code by itself |
| Making both pipelines in the warm-up | a game that uses the features would wait on its loading screen for pipelines it never draws with |
| Choosing per object (is a decal near, is it in a probe volume) | more pipeline changes and draws; the lights' clusters know it per pixel only. The view knows it for free |

## How it works

`me/render/LeanPipelines.h`:

- `SceneRenderer::renderView` works out what the view has once its lights, probes and decals are known (`viewFeatures`): the
  same facts that go into the frame data. `LeanPipelines::beginView` turns that into what is **missing**.
- Where a pipeline is bound, `LeanForms::pick` returns the lean form of the full pipeline for what is missing, if it is
  compiled. If there is none yet, it asks for one and returns the full one.
- **When one is made:** the view has gone without the same features for 30 frames (a decal that comes and goes makes
  nothing), the game is not loading, no other pipeline is being compiled; then two per view, on the pipeline threads.
- **A feature appears** (the first probes of a map are loaded, a shot leaves a hole): the same frame is drawn with the full
  pipelines, which exist. Nothing is compiled.
- **Who uses it:** materials in the forward pass and the G-buffer (also culled on the GPU, and visual effects), the deferred
  lighting, the trace of screen-space GI, volumetric fog, terrain, grass, trees drawn as pictures, water. A renderer extension
  asks `PostProcess::lean` with its own pipeline; a lighting path gets `LightingPathInit::lean`.
- **WebGPU:** the full pipelines only. WGSL is text, and browsers cannot compile in the background without a cost
  ([pipeline cache](pipeline-cache.md), section 5).

A new feature that every lit pixel has to ask about gets a constant next to the others in `me_core.slang`, a bit in
`ShaderFeature` and a line in `viewFeatures`. The question to the frame data stays: a full pipeline draws such views too.

## Tests

- `render_tests --lean-only --gpu <out>`: every combination of baked light, decal and light pattern in both lighting paths,
  the same picture with full and lean pipelines; a game that plays: no pipeline while loading, no frame that makes or waits for
  one, and the frame a decal appears in shows it.
- `render_tests --lean`: every picture test with lean pipelines (they are made at once then). The tests of light probes and
  lightmaps always draw this way.
- `shaderFeatures` of the engine's shaders is checked: a feature whose constant got lost would silently cost everybody again.
- `render_tests --validation` now also counts what the validation layers report as warnings: a texture whose format was not
  the shader's had been one, and had gone unnoticed.

## Result

RTX 3070, 1920x1080, `render_bench` with and without `--lean off`, taking turns, median of three runs of 300 frames (runs differ
by at most 0.012 ms):

| | full | lean | |
|---|---|---|---|
| interior, forward: total | 1.448 ms | 1.331 ms | -8.1 % |
| interior, deferred: total | 1.660 ms | 1.523 ms | -8.3 % |
| forest, forward: total | 1.853 ms | 1.746 ms | -5.8 % |
| forest, deferred: total | 1.993 ms | 1.860 ms | -6.7 % |
| interior, deferred: the lighting pass | 0.547 ms | 0.417 ms | -24 % |
| forest, deferred: the lighting pass | 0.374 ms | 0.258 ms | -31 % |

The lighting pass is back at what it took before the features (0.417 and 0.261 ms in the table at the top, measured on another
day), and so are the totals.

## Open

- Light probes are the largest single part. Making their code smaller helps the games that use them.
