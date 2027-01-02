# Rendering (data)

What the world looks like, as plain data that every process shares. This package has **no graphics code**: it defines the components and asset formats, registers them, and lets them replicate. The dedicated server keeps them too (it has no GPU) so that clients learn what to draw; [Graphics (Vulkan)](package:me.graphics) and a render pipeline such as the [Universal Render Pipeline](package:me.render.universal) draw them on clients and in the editor.

| Component | What it is |
|---|---|
| [Model](api:Model) | a mesh with a material, tint, shadow flags and rendering layers; a new one is the built-in cube with the Default Lit material (details below) |
| [Foliage](api:Foliage) | many copies of one model (grass, bushes, trees) drawn without an entity each: the copies are in a `.foliage` file and drawn as instances of one mesh, up to a distance from the camera. Hierarchy → **Convert to Foliage** makes one from entities that show the same model |
| [DirectionalLight](api:DirectionalLight) | the sun: parallel light with cascaded shadows, optionally with a [pattern](#patterns-of-lights) |
| [PointLight](api:PointLight), [SpotLight](api:SpotLight), [AreaLight](api:AreaLight) | local lights with a range, optionally shadowed; point and spot lights can cast a pattern ([below](#patterns-of-lights)). *Lens Flare* off: no [star](volumes.md#lens-flares) in the picture, for lights without a lamp |
| [LightBaking](api:LightBaking) | what a bake of the light does with a `Static` entity: a lightmap (as without the component), light probes only, or nothing; and how fine its lightmap is. Lights have a `Mode` for the same purpose. See the manual, [light modes](shadows-and-gi.md) |
| [ReflectionProbe](api:ReflectionProbe) | what shiny surfaces in a box reflect: the surroundings of one place in it, baked, taken on demand or live |
| [Decal](api:Decal) | a picture thrown onto the surfaces in a box: dirt, cracks, markings; marks from code: [Decals](api:Decals) (manual: [Decals](decals.md)) |
| [AmbientLight](api:AmbientLight) | sky / equator / ground colors lighting everything a little |
| [Volume](api:Volume) | post-processing, sky, fog and clouds for a place or everywhere, from a `.volume` profile. See [Volumes](volumes.md) |
| [LocalFogVolume](api:LocalFogVolume) | a box of volumetric fog |
| [Camera](api:Camera) | the player's view: perspective or orthographic, field of view, range, priority, background, the part of the screen it draws (split screen) or a render texture it draws into (mirrors, monitors, minimaps), and what it leaves out to be cheaper. Clients only (a `ClientOnly` entity or created by client code), nothing is replicated; the camera with the highest priority draws. See [Input and cameras](input-and-cameras.md) |

Light units are physical (lux, lumens, EV100): see [Volumes](volumes.md#units).

Assets: `.volume` (volume profiles), `.reflectionprobe` (what a reflection probe saw when it was baked), `.rendertexture` (render textures: a size in pixels; a camera draws the picture, materials and UI images show it), `.mesh` (imported models, see [Model import](package:me.modelimport.assimp)), `.mat` materials and shader graphs ([Shader Graph](package:me.shadergraph)).

## Patterns of lights

The **Cookie** of a light is a texture it shines through. It colors the light and darkens it, never brightens it: `Intensity` stays the brightness where the texture is white.

| Light | A picture | A light profile (`.ies`) |
|---|---|---|
| [SpotLight](api:SpotLight) | over the whole cone, upright as the entity is: a torch's rings, a window, a projector | around the forward axis, as far as the cone is open |
| [PointLight](api:PointLight) | a panorama around the lamp (twice as wide as high, its middle in front of the entity): a lantern | the lamp's bottom points along the entity's -Y |
| [DirectionalLight](api:DirectionalLight) | repeats every `CookieSize` meters around the entity's position and moves with it: shadows of clouds or leaves, a grating. The texture should tile | ignored |

Makers of lamps publish **`.ies` files** (IES LM-63) that say how bright a lamp is in each direction: the soft edges and rings on a wall that a plain cone does not have. Put the file into `Assets` and choose it as the cookie. Only its shape is used, 1 in the brightest direction. For a spot light open the cone wide enough for the lamp (Outer Angle up to about 85°), or the cone cuts it off. Photometry of type C is read, which is what lamps for buildings and streets use.

```csharp
// Scripts/Server/CloudShadowSystem.cs
using System.Numerics;

/// <summary>Clouds drift over the land: the sun's pattern moves with its entity.</summary>
public sealed class CloudShadowSystem : ServerSystem
{
    /// <summary>Moves the sun's entity, not its direction.</summary>
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Transform, DirectionalLight>())
            World.Get<Transform>(e).Position += new Vector3(3, 0, 1) * dt;
    }
}
```

How sharp patterns are is **Decal resolution** in Project Settings → Quality. Fog, water and transparent materials show them too. Area lights have none, and [baked light](shadows-and-gi.md) does not see them: leave a light with a cookie *Live* or *Mixed*.

## A model's mesh and material

A new `Model` (Add Component, **Entity → 3D Object**, `new Model()` in C#, MCP tools) has its values filled in, visible in the inspector:

- **Mesh** = the built-in **Cube** (`BuiltinAssets.Cube`); the other built-ins: Sphere, Plane, Cylinder, Capsule. The picker lists them first, marked "(built-in)".
- **Material** = the built-in **Default Lit** (`BuiltinAssets.DefaultLit`): the parts of an imported model get the materials its importer made for them; parts without one, built-in meshes and meshes without parts get the default lit material (vertex colors × tint).

A missing value is never replaced silently:

| Case | What shows |
|---|---|
| Mesh cleared (`AssetRef.None`) | nothing is drawn; the inspector warns, the Scene view shows the entity as an icon |
| Mesh set but not imported / the file is gone | the **error mesh**: a cube with the error material, a warning in the console |
| Material cleared | the **error material**: a magenta and black checker (0.5 m cells in world space, unlit), a warning |
| Material missing, not a material or shader graph, or its shader did not compile | the error material, a warning with the reason |
| A visual effect did not compile | the error mesh (0.5 m) where the effect plays |
| A mesh or texture is still loading (editor) | nothing / the texture's default until it is there: not an error |

The console warning comes once per entity and reason (with the entity's name), not every frame. The error material casts shadows like any opaque surface and works in every pass (prepass, shadows, MSAA, motion vectors) on Vulkan (Full and Compat) and WebGPU.

Scenes and prefabs saved before version 4 had 0 both for the cube and for "the model's own materials"; loading them turns those zeros into Cube and Default Lit, so old scenes look the same. `Foliage` follows the same rules.

## Usage example

Because it is data, game code renders by changing components on the server - no draw calls:

```csharp
// Scripts/Server/LampSystem.cs
using System.Numerics;

public sealed class LampSystem : ServerSystem
{
    public override void OnStart()
    {
        var lamp = World.Create();
        World.Add(lamp, new Transform { Position = new Vector3(2, 0, 0), Scale = new Vector3(0.3f, 2, 0.3f) });
        World.Add(lamp, new Model { Tint = 0xFF40C0FF });          // packed 0xAABBGGRR: orange
        World.Add(lamp, new PointLight { Color = 0xFF40C0FF, Intensity = 4e6f, Range = 8f, CastShadows = 1 });
    }

    public override void OnTick(float dt)
    {
        // flicker: replicated to every client that sees the lamp
        foreach (var e in World.Query<PointLight>())
            World.Get<PointLight>(e).Intensity = 3.5e6f + 0.5e6f * MathF.Sin(Environment.TickCount64 * 0.01f);
    }
}
```

A model asset is usually set in the editor (drag a model into the scene, or pick it in the Inspector), or held in an [AssetRef](api:AssetRef) field of your own component and copied into `Model.Mesh`. The **Orbiting Lights** sample builds a whole scene this way.

Colors are packed sRGB `0xAABBGGRR` (red in the lowest byte), the format the GPU reads directly.

## Meshes made by code

A game that generates its world (roads, caves, ground, buildings) makes the meshes itself. [RuntimeMeshes](api:RuntimeMeshes) gives one a name, and the [AssetRef](api:AssetRef) it returns goes wherever an imported model does: `Model.Mesh`, the mesh of a `Collider`, `Foliage.Mesh`. No file is written.

```csharp
var mesh = new MeshData();
int a = mesh.AddVertex(new Vector3(0, 0, 0)), b = mesh.AddVertex(new Vector3(0, 0, 4));
int c = mesh.AddVertex(new Vector3(4, 1, 4)), d = mesh.AddVertex(new Vector3(4, 1, 0));
mesh.AddQuad(a, b, c, d);                          // counter-clockwise, seen from above
AssetRef ramp = RuntimeMeshes.Set("ramp/1", mesh);

World.Add(e, new Model { Mesh = ramp });
World.Add(e, Collider.FromMesh(ramp));             // package me.physics
```

- [MeshData](api:MeshData) is a set of lists: positions, normals (left empty, smooth ones are worked out), texture coordinates, colors, indices, and parts with materials of their own. It belongs to no world, so fill it on another thread when that takes long: `MeshData mesh = await Task.Run(() => BuildRoad(seed, piece));`, then `RuntimeMeshes.Set`.
- **The mesh does not go over the network, its name does.** The server and the clients make the same mesh from the same numbers (a seed, a place): the server to collide with, a client to draw it and to predict its player. A mesh that is not made yet is not drawn and collides with nothing; it shows up as soon as it is made.
- **Say in the name everything the mesh is made from**: `$"ground/{seed}/{x}/{z}"`. One name then always means one mesh, also when a client is a moment behind the server.
- `Set` with the same name and other data replaces the mesh: what shows it and what collides with it follows.
- [RuntimeMeshes.Remove](api:RuntimeMeshes.Remove) frees it, on the graphics card and in physics too. Each world removes what it made, and a world that stops removes everything. A server and a client in one process (play mode, a co-op host) share a mesh; it is there until both have removed it.
- Far away the mesh is drawn with fewer triangles, like an imported model. The copies are made in the background when it is first drawn, and open edges stay as they are, so pieces of ground next to each other show no gap. Set [MeshData.Simplify](api:MeshData.Simplify) to false for a mesh that you replace all the time.
- [MeshData.Use](api:MeshData.Use) says what it is for: `MeshUse.Draw` for things nobody bumps into, `MeshUse.Collide` for a coarser mesh that only collides.

### Ground of several textures

A road's shoulder that passes into grass is one mesh with weights: `MeshData.Layers` says how much of four layers each vertex shows, and what they leave is the material's base. The material decides what the layers look like: Create → **Layered Material** makes one with the shader *Layered Lit* ([Shader Graph](package:me.shadergraph)).

```csharp
// across the road: asphalt is layer 1, gravel layer 2, the base is grass
for (int i = 0; i <= Steps; i++)
{
    float side = MathF.Abs(i / (float)Steps - 0.5f) * Width;       // m from the middle
    float asphalt = Math.Clamp((3.5f - side) / 0.3f, 0, 1);
    float gravel = Math.Clamp((5.5f - side) / 1.5f, 0, 1) * (1 - asphalt);
    mesh.AddVertex(PointAcross(i));
    mesh.Layers.Add(new Vector4(asphalt, gravel, 0, 0));
}
AssetRef road = RuntimeMeshes.Set(name, mesh);
World.Add(e, new Model { Mesh = road, Material = groundMaterial });  // an AssetRef field set in the Inspector
```

The layers are placed in the world, so the pieces of a ground fit together without texture coordinates. Weights change between two vertices: put vertices closer together where an edge should be sharp, and give the layers height maps so that stones stand out of the grass instead of fading. A mesh has `Colors` or `Layers`, not both.

The sample **Ground from Code** of [Physics](package:me.physics) has a server and clients that make the same hills, with balls rolling down them.

## Per-entity material values

A **MaterialValues** component changes up to four properties of the entity's material for that entity only, without a material per entity: team colors, a hit flash, a dissolve amount, a poster with its own picture. In the Inspector pick the properties from the material's list and set their values. From code:

```csharp
var values = new MaterialValues();
values.Set("_BaseColor", new Color32(255, 40, 40, 255)); // the property's reference, as in the graph's blackboard
values.Set("_Dissolve", 0.3f);
values.Set("_BaseMap", skin); // an AssetRef: a texture, or the render texture a camera draws into
World.Add(enemy, values);
```

Values are written as in .mat files (colors in sRGB) and replicate like any component. Entities with different values are still drawn together: instancing and GPU culling keep working, because each entity's instance points to its own copy of the material's values. Only shader graph materials (a .mat or a .shadergraph) read them, and a property the material does not have is ignored. A renderer feature that draws the entity with another material uses that material's own values.

A texture property takes a texture or a render texture; an empty one means the material's own, and so does one that is still being loaded. Entities with the same textures share them, however many there are. On the Full tier entities with different textures are still drawn together; on the Compat tier and in browsers every set of textures is a draw of its own, so prefer a few textures for many entities there. In-world UI follows the pointer only on screens whose own material shows the UI's texture, not on ones that get it through MaterialValues.

## Blend shapes

A face that smiles, eyes that close, the chin of a character creator, an elbow that keeps its volume: shapes that bones cannot make are **blend shapes** (morph targets in glTF, shape keys in Blender). They [come with the model file](package:me.modelimport.assimp), for still models and for models with bones, and each has a weight: 0 is the plain model, 1 the whole shape. Below 0 and above 1 are allowed.

Add a **Blend Shapes** component to the entity with the model: the Inspector lists the model's shapes with a slider each. The component is a part of the entity, so it is saved in scenes and prefabs and, set by the server, reaches every player:

```csharp
// server: the face the player made in the character creator
var face = new BlendShapes();
face.Set("noseWide", player.NoseWidth);
face.Set("jawNarrow", player.Jaw);
World.Add(character, face);
```

What only the player's own computer has to know does not need the component and is never sent. [BlendShapeWeights](api:BlendShapeWeights) holds any number of shapes:

```csharp
// client: the mouth follows the voice
BlendShapeWeights.Set(speaker, "jawOpen", loudness);
BlendShapeWeights.Clear(speaker, "jawOpen");      // back to what the clips and the component say
```

- **Who decides**, from the weakest to the strongest: the weight in the model file, the entity's `BlendShapes`, the [clips](package:me.animation) that play on it (as far as they are blended in), `BlendShapeWeights`.
- `BlendShapeWeights.Names(entity)` gives the names of the model's shapes, `Get` the weight a shape is drawn with now. For weights set every frame, keep `BlendShapes.Hash(name)` instead of the name.
- Names a model does not have are ignored, so the same weights fit different heads.
- One component holds up to 128 shapes; clips and `BlendShapeWeights` have no limit.
- **What it costs**: a model without shapes, or with all of them at 0, is drawn as if they did not exist. A shape with a weight costs only the parts of the model it moves, once per frame, however many passes draw the model. Entities with a shape at work are not drawn together with plain copies of the same model.
- Shadows, motion blur, temporal anti-aliasing, ambient occlusion and [live light](package:me.livelight) see the changed shape. Physics and navigation use the plain model.
- AI assistants list and set the shapes with the MCP tool `render_blend_shapes`.

## Rendering layers

`Model.Layers` is a bit mask (layer 0 = 1, layer 1 = 2, ...). It does not hide anything by itself: decals (`Decal.Layers`) and renderer features use it to pick objects, e.g. draw layer 1 again as an outline or through walls (Project Settings → Rendering → Renderer Features).

## Settings

Project Settings → **Rendering**: background color, field of view, render path, light limits, shadows (cascades, resolution, filtering: hardware PCF or PCSS soft shadows, local light atlas and caching, bias), the list of **renderer features**, **light assignment** and **culling** (Auto, CPU or GPU: on Auto, views with many lights sort them into clusters in a compute shader, and large scenes are culled on the GPU and drawn with multi-draw indirect where the device can), the **mesh arena** (how big the buffers that static meshes share get, so that one call draws different meshes; see [graphics hardware](graphics-hardware.md)), **mesh memory** (how much the meshes on the graphics card may take before unused ones are dropped), **placed decals** (how many marks from code a world keeps), **material batching** (one call draws objects with different materials of one shader graph), the **Graphics API** (what a game client tries first: Auto = Vulkan, and WebGPU with the package [Graphics (WebGPU)](package:me.graphics.webgpu) when Vulkan cannot run) and **Full tier** (off: game clients use the Compat tier on every computer, to see how the game looks on older graphics cards). They are stored here, in the data package, so that a dedicated server build carries the same settings file; only clients use them.

## The graphics device (C#)

`Graphics` says what the client draws with: `Graphics.Backend` (`Vulkan` or `WebGPU`; `None` on the dedicated server), `Graphics.Tier` (`Full`, or `Compat` on older graphics cards and on WebGPU), `Graphics.TierReason` (why this tier), `Graphics.BackendReason` (why this API: what asked for it and what did not start before it), `Graphics.Adapter` (the card) and `Graphics.ApiVersion`. F3 in the game client shows the same. On Compat the renderer limits the expensive effects by itself ([Universal Render Pipeline](package:me.render.universal)); a game may also hide options that are not there:

```csharp
if (Graphics.Tier == GraphicsTier.Compat)
    Log.Info($"Older graphics card ({Graphics.Adapter}): {Graphics.TierReason}");
```

### The player's choice of API

The engine has no settings menu of its own; a game offers the choice of API in its own (e.g. Settings → Graphics → API: Auto / Vulkan / WebGPU). The choice is stored in the client's Prefs (key `graphics.api`) and applies from the next start of the game: the client reads it before it opens its window. It is a preference: when that API cannot run on the computer, the game uses the other one. `--rhi` on the command line comes first.

```csharp
// in a client system (Prefs is the client's prefs)
if (GraphicsSettings.IsApiAvailable(GraphicsApi.WebGPU))   // the build has the package me.graphics.webgpu
{
    GraphicsSettings.SetApi(Prefs, GraphicsApi.WebGPU);     // saved at once
    Session.Restart();                                      // the game starts again with the same command line
}
GraphicsApi chosen = GraphicsSettings.GetApi(Prefs);        // Auto, Vulkan or WebGPU
```

`Session.Restart()` only notes it in the console in the editor's play mode and on a server.

### Window mode, resolution, V-Sync and frame rate limit

`DisplaySettings` changes the game window while the game runs: **window mode** (`Windowed`, `Borderless`: without a frame over the whole display at the desktop's resolution, `Fullscreen`: exclusive, the display switches to the chosen resolution), **resolution** (a window's size, or the display mode in Fullscreen) and **V-Sync** (frames wait for the display: no tearing, at most its refresh rate; off: as many frames as the computer draws, evenly and with the least delay; a picture may tear on a display without G-Sync / FreeSync). `Apply` changes the window before the next frame and stores the choice in the client's Prefs (`display.windowMode`, `display.resolution`, `display.vsync`); the client reads them at its next start, before it opens the window. Without a choice the window follows Project Settings → Player (window size, Fullscreen = borderless, V-Sync); `--no-vsync` on the command line still turns V-Sync off. A window that is larger than the display has room for (one of the display's own size, say) is made smaller in the same proportions, so that its title bar stays on the screen; `Current` then tells its real size. `Borderless` looks like full screen, but the display stays shared with other programs; only `Fullscreen` lets the graphics driver take it for the game alone.

```csharp
// Settings → Graphics in a client system (Prefs is the client's prefs)
var now = DisplaySettings.Current;                          // null in the editor's play mode and on a server
foreach (Resolution r in DisplaySettings.Resolutions)       // the display's, largest first: 2560x1440, 1920x1080, ...
    Log.Info($"{r.Width} x {r.Height} at {r.RefreshRate:0} Hz");
DisplaySettings.Apply(Prefs, new DisplayChoice(WindowMode.Fullscreen, new Resolution(1920, 1080), VSync: false));
DisplayChoice? stored = DisplaySettings.Load(Prefs);        // the player's choice (null: none)
DisplaySettings.Reset(Prefs);                               // back to Project Settings → Player at the next start
```

A resolution the display does not have in Fullscreen becomes the closest larger one (none larger: the desktop's). In the editor's play mode there is no game window: `IsAvailable` is false, `Apply` stores the choice and notes it in the console, the editor's window does not change. A client started in the background by an AI assistant's tools (`--background`) draws offscreen: `Windowed` changes the size of its frames, the other modes only show in `Current`.

`DisplaySettings.FrameRateLimit` is the most **frames per second** the game draws, 0 = no limit. It starts as Project Settings → Player → *Frame rate limit* (0 unless you set it) or the player's stored choice, and game code changes it at any time, from the next frame on:

```csharp
DisplaySettings.ApplyFrameRateLimit(Prefs, 144);            // the player's choice in a settings menu: set and stored for the next start
DisplaySettings.FrameRateLimit = 60;                        // only now, not stored: e.g. while a menu is open
int? chosen = DisplaySettings.LoadFrameRateLimit(Prefs);    // the stored choice: 0 = no limit, null = none
```

With V-Sync on, the lower of the limit and the display's refresh rate holds. The limit works in the editor's play mode too (it then holds the whole editor), and in a browser, where animation frames are left out. Frame generation (DLSS, FSR, XeSS) adds its frames on top: the limit counts the frames the game renders. A client started with `--fps-limit N` begins with that limit instead. The time spent waiting is the statistic `Stat.WaitFrameLimit`.

### HDR on the display

On a monitor with HDR turned on in the system the game can show highlights brighter than white: the sun, lamps, sparks. Turn it on in Project Settings → Player → *HDR*, or let the player choose. Where the display has no HDR the picture is the usual one, and it changes over by itself when the window moves to another monitor or HDR is switched in the system.

Brightness is in **nits** (cd/m²), and 0 follows the display:

| | Means | Typical |
|---|---|---|
| **Paper white** | a white sheet of paper in the scene: how bright the whole picture is | 100 in a dark room, 200 to 300 by day |
| **Peak brightness** | the brightest highlights; the tonemapper fits the picture to it | what the monitor can: 400 to 2000 |
| **UI brightness** | white of the UI; 0 = as paper white | 150 to 250 |

```csharp
// Settings → Graphics in a client system
HdrStatus hdr = DisplaySettings.Hdr;                        // IsAvailable, IsActive, Reason, and the brightness in use
hdrRow.Visible = hdr.IsAvailable;
DisplaySettings.HdrChoice = new HdrChoice(true, PaperWhite: 200, Peak: 800);  // while a slider moves: at once, not stored
DisplaySettings.ApplyHdr(Prefs, DisplaySettings.HdrChoice);                   // set and stored for the next start
HdrChoice? stored = DisplaySettings.LoadHdr(Prefs);                           // null: none
```

Monitors often report a wrong peak, so give the player a **calibration** screen: `DisplaySettings.ShowHdrCalibration(0.3f, 0.2f, 0.4f, 0.4f)` draws a very bright field with a square in it over that part of the window (left, top, width, height in parts of the window). The player raises the peak until the square cannot be seen any more; `HideHdrCalibration()` takes it away.

- It works with Vulkan (Windows, macOS, Linux with Wayland) and in browsers that offer it, where the UI brightness and the calibration field have no effect. The editor's Game view, render textures and frames drawn in the background are not in HDR.
- All tonemappers fit the picture to the display. Up to middle gray it looks like the usual picture.
- `--hdr=off|on|hdr10|scrgb` on the command line overrides the settings. `--hdr=simulate` runs the HDR path on an ordinary monitor, everything above white is cut off: to see that nothing breaks, not what HDR looks like. F3 shows what is in use.
- The choice is stored in the client's Prefs (`display.hdr`, `display.hdrPaperWhite`, `display.hdrPeak`, `display.hdrUi`); `DisplaySettings.Reset` forgets it.

How it works: [HDR on the display](https://github.com/kaybenot/multi-engine/blob/main/docs/design/hdr-output.md).
