# Shader warm-up and the pipeline cache

## Why new hardware stutters

A game's shaders are compiled ahead of time (Slang → SPIR-V / WGSL, when building or in the editor), so the game never compiles shader source. The last step is the driver's, on the player's machine: it turns SPIR-V into machine code for *that* graphics card, separately for every **pipeline** (shader + target formats + MSAA + depth, cull and blend state). This happens the first time a pipeline is used and takes from a few to tens of milliseconds — longer than a whole frame. Hence the stutter the first time a new material, effect or shadow cascade shows up.

Game developers rarely see it: their driver has its own cache of compiled shaders, filled while making the game. A player with a new card, after a driver update or after switching MSAA has an empty one. The machine code cannot ship with the game, because it depends on the player's card and driver version. So the engine does two things:

- **The warm-up**: it makes the pipelines before they are needed — at the first launch, under every map's loading screen, or in the background — on several threads at once.
- **A persistent cache**: the result is kept on the player's disk (`%LOCALAPPDATA%\<company>\<game>\ShaderCache` on Windows, `~/.cache/<company>/<game>/ShaderCache` on Linux; in the editor `Library/ShaderCache`), so the next start only reads it.

## Settings (Project Settings → Rendering → Shader Warmup)

| Setting | What it does |
|---|---|
| **At first launch** | a "Preparing shaders" screen at start when the cache is empty or invalid (the first launch, a new card, driver, game version): the engine's pipelines for the current quality, the recorded keys and Always warm |
| **On map load** | under every map's loading screen: the materials, shader graphs and visual effects of its scenes, streaming cells and prefabs (also those the game spawns from code: recorded in Play), then two frames from the player's camera (after a camera cut and the next one) that compile the rest |
| **In the background** | the same as at the first launch, on every start, without a screen (the game runs) |
| **Missing pipeline** | what happens when a pipeline is missing during gameplay after all: *Wait* — compile at once (a correct picture, maybe a stutter); *Skip until ready* — compile in the background, the object is not drawn for a few frames. A material can override it (`"missingPipeline": "wait" \| "skip"` in its `.mat` file). Visual effects always appear only when ready |
| **Record keys in Play** | Play mode writes the material pipelines made during gameplay into `ProjectSettings/PipelineKeys.txt` (variants the settings cannot tell), and the prefabs the server spawns from code (`World.Instantiate`) into `ProjectSettings/SpawnedPrefabs.txt` — per map, one `<prefab> <map>` line each, lines can be added by hand. A game build copies both files into `Content/`: the keys are warmed up at the first launch, the prefabs' materials and effects with their map |
| **Always warm** | materials, shader graphs, effects or folders (e.g. `Assets/UI`) no map refers to |
| **Compile threads**, **Cache size limit** | the compile threads (0 = automatic), the cache file's size limit |
| **Built-in screen** | the built-in screen with a progress bar (English or Polish, as the system's language); off: the game draws its own |

Defaults: *At first launch* + *On map load*, *Wait*. The same section shows the editor's cache and the buttons **Clear cache**, **Warm up now** and **Simulate first launch** (the time is in the log).

## Shaders without what a scene does not use

Every lit shader can draw light probes, lightmaps, decals, light patterns (cookies, light profiles) and reflection probes. A graphics card sets registers aside for the longest way through a shader, so this code makes every pixel slower, also where nothing of it runs. When a view has gone without some of these for half a second, the renderer therefore makes a second, **lean** pipeline from the same shader with their code switched off, and draws with it once it is compiled.

- There is nothing to set, and no picture changes: the complete pipeline is always there and draws the frame in which the first decal or probe appears.
- The warm-up makes only the complete pipelines. The lean ones are compiled during the first seconds of play, two per frame and only while nothing else is being compiled; no frame waits for them. They are kept in the cache too, so on the next start they are ready almost at once.
- What helps the most: a scene that uses none of the five. One of them alone (light probes the most) already takes back a part of the gain.
- Those of materials are named `<shader> (lean)` in debugging tools.
- Shader graphs, custom function nodes and effects get this by themselves. In a browser (WebGPU) the complete shaders are always used.

## Tutorial: a "Preparing shaders" screen at the first launch

The built-in screen suits most games, and a game with its own [loading screen](loading-screens.md) (Project Settings → Player) shows that one here too, with `$step` = "Shaders". To draw something else in code (a logo, tips, an animation), turn **Built-in screen** off and in a client system:

```csharp
using MultiEngine;

public sealed class PreparingShadersScreen : ClientSystem
{
    public override void OnTick(float dt)
    {
        // the first launch (new card, driver, game version) and the warm-up runs
        bool preparing = ShaderWarmup.IsFirstLaunch && ShaderWarmup.IsRunning;
        float progress = ShaderWarmup.Progress;   // 0..1
        // show / hide the game's own screen from these two values (e.g. a UI document with a progress bar)
    }

    [Handler]
    void OnWarmupDone(in ShaderWarmupCompleted e) =>
        Log.Info($"shaders ready: {e.Pipelines} pipelines in {e.Seconds:0.0} s");
}
```

When the game wants to warm up more (a level the player is about to enter, a shader only a script uses):

```csharp
WarmupHandle h = ShaderWarmup.Begin(WarmupScope.Map("Crypt") | WarmupScope.Recorded);
ShaderWarmup.Prewarm(myEffectMaterial);
...
if (h.IsDone) EnterLevel();   // h.Progress, h.Cancel()
```

`ShaderWarmup.Progress` and `h.Progress` never go back (also when a step finds more pipelines to compile or another warm-up is queued), so a progress bar can show them as they are.

A "Clear shader cache" button in the game's options is a good idea (`ShaderWarmup.ClearCache()`): the next start prepares the shaders again. Numbers for a debug overlay: `Graphics.PipelineStats` (pipelines made, made during gameplay, cache hits). On a dedicated server (no graphics) the whole API is safe and does nothing.

## Renderer features

A feature that draws objects with another depth test, cull mode or material (Render Objects, outlines, "seeing through walls") or a full-screen material uses pipelines the quality settings do not tell: each such combination is a pipeline of its own, compiled the first time it is drawn. The feature declares them in `Prewarm` (C#) / `prewarm` (C++) with the same settings as in `Record`; the warm-up calls it after `Create`, and a variant without an override material goes to every material of the queue — loaded now or loaded later by a map's warm-up. The built-in Full Screen Pass and Render Objects do it themselves.

```csharp
public override void Prewarm(PrewarmContext ctx)
{
    ctx.DrawRenderers(new DrawRenderersSettings(RenderQueue.Opaque) { DepthTest = DepthTest.Greater, DepthWrite = false });
    ctx.FullScreen(_effect!);   // the material made in Create
}
```

C++: `void prewarm(FeaturePrewarm& warm) override` with `warm.drawRenderers(settings)` and `warm.fullScreen(material)`; the feature's own pipelines made there compile in the background (an `rhi::AsyncPipelines` scope).

## How to check it

- The client's log (with **Debug HUD in builds** or `--pipeline-warnings`): `pipeline '<name>' (<key>) created during gameplay (X ms) at <file:line>: add it to the shader warm-up`.
- The profiler: "Pipeline compile" zones (with the pipeline's name), the threads "Pipelines N", the counter "Pipelines created" on the timeline.
- The Frame Debugger: at the pipeline of the selected draw / dispatch — "Created in this frame (X ms)" when that frame compiled it.
- AI assistants: the MCP tool `shader_warmup_status` (state, numbers, the latest pipelines made during gameplay).
- `--record-pipelines <file>` in a game build appends the keys of a test session (the format of `PipelineKeys.txt`).

## In C++

`SceneRenderer::prewarmEngine()`, `prewarmMaterial(asset)`, `prewarmEffect(asset)`, `prewarmRecipe(...)`, `setMissingPipelinePolicy(...)`; steps and progress: `me/render/ShaderWarmup.h`; all of it for a game's view (the modes of the settings, the screen, the C# bridge): `me/render/GameWarmup.h`. Renderer extensions (`RendererExtension`) report their pipelines in `prewarm(const ExtensionPrewarm&)`: they call their own getters and the `rhi::AsyncPipelines` scope moves the compile to the threads. A module without `prewarm` works, but the test `pipeline_cache_tests` (in `build.bat test`) catches it. The RHI side: [Graphics](package:me.graphics).
