# 1. Your first scene

You create a project, get to know the editor's windows and build a simple level: a floor, light and a camera. At the end you run play mode.

## A new project

1. Start [Multi Engine Hub](https://github.com/kaybenot/multi-engine-hub) (the list of your games and engine versions) and install an engine version on its **Engines** page if you have none.
2. On the **Projects** page click **New project...**, type the name `FirstGame` and pick a folder (**Browse...**). A project is an ordinary folder of its own, never inside the engine.
3. Leave **Create a git repository** checked: the game has its own repository, separate from the engine.
4. **Create**. The engine's editor makes the project from its template and opens it.

The project's **C# namespace** is its name (`FirstGame`). The scripts of the next parts use it.

## The editor's windows

| Window | What for |
|---|---|
| **Scene** | the 3D view. RMB + WASD/QE: fly, LMB: select, W/E/R: move / rotate / scale, F: frame the selection |
| **Game** | what the player sees (a tab next to Scene) |
| **Hierarchy** | the entities of the open scene |
| **Inspector** | the components of the selected entity (or the settings of the selected file) |
| **Project** | the project's files: `Assets/` (content) and `Scripts/` (C#) |
| **Console** | logs and errors |

Windows can be dragged and docked as tabs. **Window → Reset Window Layout** brings back the starting layout.

The scene `Assets/Scenes/Main.scene` starts with three entities: **Main Camera**, **Sun** and **Sky**. Select **Main Camera** in the Hierarchy. The Inspector shows its components:

- `Transform`: position, rotation, scale. Almost every entity has one.
- `Camera`: field of view, clipping range, background color.
- `ClientOnly`: this entity does not exist on the server. Every client makes its own copy of the camera and moves it itself.

That is what everything in the game looks like: an entity and a list of components. There are no "object types".

## A floor

1. **Entity → 3D Object → Cube**. A 1 m cube appears, standing on the ground in front of the scene view's camera.
2. Rename it to `Floor` in the Inspector (the field at the top, or F2 in the Hierarchy).
3. In `Transform`, set **Position** to `0, -1, 0` and **Scale** to `30, 1, 30`. A cube stands with its bottom on its position, so its top face is now at height 0.
4. In the `Model` component, change **Tint** to grey or green.
5. **Add Component → Engine → Collider**. A collider without a `RigidBody` is a static obstacle: players will be able to walk on this floor. Click **Fit to model** so the collision shape covers the cube.

A new `Model` (from **Add Component** too) starts with the built-in **Cube** mesh and the **Default Lit** material; both show in the inspector and can be changed in the picker. A cleared mesh draws nothing, and a cleared or broken material shows the magenta and black error checker. Your own models (FBX, glTF, OBJ) can be dragged into the Project window, and from there into the Scene.

## Light

The project already has light:

- **Sun**: a `DirectionalLight`. It shines along the entity's forward axis, so you aim it by rotating it (tool E in the Scene). The sky changes with it: turn the sun low and the sky gets red.
- **Sky**: a `Volume` with the profile `Assets/Volumes/Day.volume`: the sky (which also lights the shadowed sides), automatic exposure, tonemapping, ambient occlusion and a little bloom.

Select **Sky** and click **Sunset**, **Night** or **Day** in the Inspector: the volume takes another ready-made profile and the sun turns to match. **Edit profile** opens the values. More about them: [Volumes](package:me.rendering/volumes).

## The player's camera

`Main Camera` is the player's camera. The template puts it at `0, 6, 12`, looking slightly down (**Pitch** about −23°), at the middle of the level. The **Game** tab shows what it sees, also outside play mode. For another shot, change its `Transform` in the Inspector or move it with the gizmo in the Scene (W: move, E: rotate). Angles in the Inspector are in degrees.

## Save and run

1. **Ctrl+S** saves the scene.
2. **F5** (or **> Play** in the top bar) starts play mode: a server and a client in one process. The Game window shows the client's picture.
3. The Hierarchy's toolbar now has a list of worlds: the server and every client. Switch it to the client and back to the server: the server has no camera (it is `ClientOnly`), the client has one. The Hierarchy, the Inspector and the Scene always show the chosen world.
4. **F5** again stops the game. Everything you changed while playing is gone and the scene is back as it was.

> Play mode does not save the scene to disk. It runs what is in the editor, unsaved changes included.

## Next

The level is there, but nothing happens in it. In the [next part](first-script.md) you write your first component and system in C#.
