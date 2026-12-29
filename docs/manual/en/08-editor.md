# The editor and extending it

The editor's windows dock and tab. This page explains how they help to keep a growing game in order (hierarchy folders, typed asset fields, the project's layout), how to change the editor's look (themes) and how to add your own windows, menu items, toolbar buttons and inspectors in C#.

## Opening a project

Opening a project (from Multi Engine Hub, which starts the editor with `--project`, from the File menu and with the MCP tool `project_open`) shows a loading screen: the project's name, a progress bar, the current step and the last lines of the log. The window responds the whole time: scanning files, importers, starting .NET and reading the scene run on a worker thread, the rest on the main thread in slices that fit a frame. Until it is done the editor's menus, shortcuts and windows are locked, and MCP tool calls wait for the open project. **Cancel** stops at the next step boundary (steps that cannot be interrupted safely say so) and goes back to the start screen; an error stays on the screen with a button to go back. The time of every step goes to the console ("Project opened in ...").

File → New Project... asks for two things besides the name and the folder. The **game type** says [where the server runs](single-and-multiplayer.md#game-type). **Starting settings** fit the project to the kind of game:

| Starting settings | What is different | For |
|---|---|---|
| **Most 3D games** (`standard`) | nothing: forward lighting, TAA, quality levels Low to Ultra | most games, open worlds of terrain and grass, or when you do not know yet |
| **Realistic and detailed** (`realistic`) | the render path [Deferred](package:me.render.deferred), [Surface Cache GI](shadows-and-gi.md#surface-cache-gi) in the ready-made volume profiles, contact shadows | dense models, many plants or lamps, realistic interiors on desktop graphics cards |
| **Stylized or low-poly** (`stylized`) | MSAA in place of TAA (2x on Medium, 4x on High and Ultra) | clean shapes and simple colors |
| **Browser and weak computers** (`light`) | starts with the quality level Medium, 2 shadow cascades over 80 m, a smaller shadow atlas | browser games, laptops |

They are only a starting point: each of these is an ordinary setting that you can change at any time in Project Settings, and projects you already have stay as they are. An AI assistant gets the same choice, with a description of each, in its tool `project_create`. The list is the engine's file `templates/project-presets.json`.

A new project can also be made from the command line, which is what Multi Engine Hub does: `editor --create-project <parent folder> --name <name> [--game-type multiplayer|singleplayer|both] [--preset standard|realistic|stylized|light] [--git]` copies this engine's project template into `<parent folder>/<name>` and opens it (with `--git` also a repository with a first commit). The new folder is printed on the console; a project that cannot be made prints `ERROR: ...` and ends with exit code 1 before any window opens.

The scene's first pictures do not stall frames either: meshes and textures are read in the background and appear when they are ready (an object whose mesh is still loading is simply not drawn; a texture shows its property's default until it is there).

## New versions of the engine

When the editor starts, it asks GitHub whether there is a newer release of the engine. If there is, the menu bar (and the start screen) shows **Engine <version> available** and the Console has one line about it. A click opens a dialog with the changes of every release since yours, what the new one needs (a newer .NET SDK, a new build of the project's C++ packages) and how to get it. Nothing is downloaded or installed by itself: install the release in Multi Engine Hub, next to the version you have, and open the project with it when you want to. An engine built from source is updated with git.

**Help → Check for Engine Updates...** asks again at any time. **Do not remind me of this version** hides the note until the next release, and **Edit → Preferences → Engine updates** switches the check at start off. The answer is kept for an hour, and without a network the editor says nothing. AI assistants get the same news ([AI assistants](06-ai-assistants.md)).

## Hierarchy

A scene of a networked game is flat: entities with components, no parent/child transforms (the server moves every entity on its own). So the Hierarchy organizes entities **in the editor only**; nothing of it reaches the game.

When one entity has to move with another (a weapon in a hand, the wheels of a vehicle, the parts of a building), give it an [Attachment](api:Attachment): its parent, an offset and a rotation, and optionally a bone of the parent's skeleton. After the simulation the server writes its Transform from the parent's, clients draw it from the parent's interpolated transform (bones too), so it never lags behind. Scale is not inherited. **Drag an entity onto another one** in the Hierarchy to attach it where it is; the Hierarchy then shows it under its parent (only a view: it stays in its folder), the gizmo moves its offset, and the right-click menu has **Detach**. **Create prefab** on a parent takes everything attached to it, and `World.Instantiate` creates them all and returns the parent.

| Tool | What it does |
|---|---|
| **Folders** | Named, nested groups (`Enemies/Goblins`). Create one with the folder button, or select entities and press **Ctrl+G**. Drag entities (or folders) onto a folder; drag them to the empty part of the list to take them out. New entities go into the selected folder. Saved in the scene file under `"editor"`. |
| **Show** (filter button) | Folders, **by prefab** (every instance of `Goblin.prefab` together, filled automatically), **by kind** (cameras, lights, server-only, client-only, models, prefab instances), or a flat list. |
| **Search** | A name, `#12` for an id, `c:Health` for a component. Several words: all must match. Results show their folder. |
| **Eye / lock** | Hide an entity in the Scene view, or make it unclickable there (editor only: the game still has it). |
| **Several selected** | Ctrl+click adds, Shift+click selects a range, Ctrl+A all. Delete, Duplicate (Ctrl+D), Move to Folder, Hide (H) and Lock work on all of them; the Inspector shows the last one. |

The same lists come from **Entity** in the menu bar, the Hierarchy's **+** button and its right-click menu: they share one list (packages and C# `[MenuItem("Entity/...")]` add to it).

AI assistants use the tool `scene_organize` (and `folder` in `scene_create_entities`, `scene_list_entities`).

## Prefab instances and nested prefabs

A prefab placed in a scene (dragged in, **Place in scene**, or `scene_create_entity` with a prefab) is an **instance**: its entities stay linked to the prefab. Change the prefab and every instance follows, in every scene and in every other prefab that contains it, except what the instance changed itself (its **overrides**). Where an instance stands is always its own, and so is where an attached part hangs.

| Where | What |
|---|---|
| **Inspector** of an instance | The prefab's name with **Select** (the prefab in the inspector), **Open** (edit it in the Scene view), **Overrides (n)** and **Unpack** (plain entities that no longer follow it). Overrides lists every changed field, added and removed component and deleted part, each with **Revert** and **Apply** (writes it into the prefab, so every instance gets it), plus **Revert all** / **Apply all**. |
| Overridden fields | Their names are drawn in the accent colour. Right-click the name: **Revert to prefab value** or **Apply to prefab**. |
| **Prefab inspector** (a `.prefab` selected in Project) | Edits the root's components; saved changes reach every instance. **Open in Scene view** edits the whole prefab. |
| **Open in Scene view** (also in the prefab's right-click menu) | The prefab opens like a scene: add parts, attach them, place other prefabs into it (**nested prefabs**). Save (Ctrl+S) and its instances everywhere follow. A prefab cannot be placed into itself, directly or through another prefab. |
| **Create prefab** | The entity and everything attached to it becomes a prefab, and the entities in the scene become its instance. Instances of other prefabs among them stay linked inside the new prefab: a prefab made from a placed `Goblin` is a variant of `Goblin` and follows it. |
| **Duplicate** (Ctrl+D) the root of an instance | Another instance with the same overrides and all its parts. |
| **Assets → Update Prefab Instances** | Brings every scene, map cell and prefab of the project up to date (the editor does this by itself whenever it sees a prefab change, also one made outside it). |

Scene files still contain every entity in full, with the link next to the entity's folder under `"editor"`, so the game and the server load them as before. Opening a scene whose prefabs changed while it was closed updates it (save to keep that), and a game build packs the scenes up to date with their prefabs. In a streaming map each cell is updated on its own: a part a prefab gained appears when the whole map is opened in the editor. Scenes from before links keep their copies as they were; place a prefab again to get a linked instance.

## Inspector

Every component is a section with its icon; **…** (or right-click on the header) has *Reset values*, *Copy / Paste values*, *Edit script* (C# components) and *Remove component*. Fields are in two columns, names left. The colored bar in front of a name says how the field reaches clients (green: reliable, blue: unreliable, yellow: only the owner, grey: server only); hover the name for details.

### Curves

A [Curve](api:Curve) field shows its curve; a click opens the editor. It is the same editor everywhere: component fields, the VFX Graph, the Terrain Graph, automation and modulation in the Audio Designer.

| | |
|---|---|
| Double-click | a new key |
| Drag a key, or a selected key's handles | moves it, sets its slope (Shift: also how far the handle reaches) |
| Delete | removes the selected keys |
| Right-click | a key on the curve without changing its shape, how the curve goes to the next key (hold, straight line, smooth), tangents, mirroring |
| Wheel, middle button, F | zoom (Ctrl: the time only), move, fit |

Under the curve are the selected key's numbers, what the curve does before its first and after its last key (hold, repeat, back and forth, straight on) and ready-made shapes. **Copy** and **Paste** carry a curve as text, so it goes from any curve field to any other, or into a message to a friend.

### Asset fields

A field holding an `AssetRef` takes only the kinds of files it is meant for. The picker (click the field or the magnifier) shows only those, with pictures (models, prefabs, materials, textures); dropping another kind of file is refused with a red outline. Double-click the field to find the file in the Project window.

Declare the kinds in C#:

```csharp
[Component]
public partial struct Spawner : IComponent
{
    [AssetType(AssetKind.Prefab)] public AssetRef Prefab;
    [Range(1, 50)] [Tooltip("How many may be alive at once.")] public int MaxAlive;
    [Header("Area")] [Range(0, 100)] public float Radius;
    [InspectorReadOnly] public float Timer;
}
```

Without `[AssetType]` the editor guesses from the field's name (`enemyPrefab` takes prefabs, `hitSound` audio events, `material` materials and shader graphs, `menu` / `hud` UI documents, `font` fonts).

| Attribute | Effect in the Inspector |
|---|---|
| `[AssetType(AssetKind.Prefab, ...)]` | the kinds of files an `AssetRef` takes |
| `[Range(min, max)]` | a slider (`Slider = false`: a number field limited to the range) |
| `[Range(min, max)]` on a `Curve` | the values its keys may have |
| `[Tooltip("...")]` | text when the mouse is over the name |
| `[Header("...")]` | a group title above the field |
| `[Label("...")]` | the shown name |
| `[HideInInspector]` | not shown (still saved and synchronized) |
| `[InspectorReadOnly]` | shown, not editable |
| `[ColorField]` | a `uint` (RGBA) or `Vector3` edited as a color |
| `[Degrees]` | a `float` in radians shown in degrees |

## Project window and the project's layout

Every project has the same layout, and the editor keeps to it:

| Folder | What goes there |
|---|---|
| `Assets/` | **content only**: scenes, prefabs, models, textures, materials, shader graphs, animations, UI documents (`.meui`, `.meuss`), fonts, data. Never C#, never sounds. Suggested subfolders by kind: `Scenes`, `Prefabs`, `Models`, `Textures`, `Materials`, `Shaders`, `Animations`, `UI`, `Fonts`, `Data`. |
| `Audio/` | the sound project (package `me.audio`): `Sources/` (wav, ogg, flac, mp3), `Events/` (`.audioevent`), `Mixer.json`, `audio.project.json` |
| `Scripts/Shared` | C# both sides use: components, messages (RPC), events → `Game.Shared.dll` |
| `Scripts/Server` | server systems (game logic) → `Game.Server.dll` |
| `Scripts/Client` | client systems (input, camera, effects, UI) → `Game.Client.dll` |
| `Scripts/Editor` | editor extensions (below) → `Game.Editor.dll`, loaded only by the editor, never in a game build |
| `Packages/<id>/` | a package, with the same four areas in `Scripts/` |
| `ProjectSettings/` | settings (Project Settings window) |
| `Library/`, `Builds/` | generated |

C# outside the four areas is not compiled at all, so the editor holds the line:

- files dropped into the editor go where they belong (C# into the right `Scripts/` area, guessed from what the file contains; content into `Assets/`, and when dropped on `Assets/` itself into the folder of its kind — Preferences; sounds into `Audio/Sources`);
- moves that would break the layout are refused with the reason;
- the MCP tools for AI assistants (`file_write`, `file_move`) refuse wrong places and name the right one;
- **Tools → Check Project Layout** lists misplaced files (a note in the Project window says when there are any) and moves them with one click.

The Project window has a folder tree (the `Scripts` areas say where they run), a path bar, search across the project, a filter by kind, pictures or a list (**Ctrl+wheel** changes the picture size) and the selected file's path, kind and id at the bottom.

## Scene and Game views

Their tools are toolbars at the top of the view: world or local axes, snapping (with its steps in the menu next to it), **Gizmos** (what is drawn over the scene), the Scene camera (speed, field of view, reset), and on the right which world is shown. A toolbar that does not fit scrolls with the mouse wheel. C# `[ToolbarItem("Scene")]` adds buttons here.

**The tool palette.** Everything you do with the mouse in the Scene view is a tool of the palette, the strip on the left side of the view. Exactly one tool is active, so tools never fight over a click:

| Group | Tools | Keys |
|---|---|---|
| **Transform** | Move, Rotate, Scale: select entities and change them with the gizmo | W, E, R |
| **Curves** | Curve points (when an entity with a Spline is selected, a road or a river too): drag them, Ctrl+click adds one, Alt+click removes one; on a curve with handles the clicked point shows its two handles | Shift: up and down |
| **Terrain** (package Terrain) | Sculpt, Paint, Holes (when the scene has a terrain) | `[` `]` brush size |
| **Modeler** (package Modeler) | Draw shape, Cut opening, Measure, Paint, Edit mesh | B, C, T, N (shapes), U, G, Tab |
| **Navigation** (package Navigation) | Link ends (when an entity with a NavLink is selected): drag its start and end | Shift: up and down |
| **Animation** (package Animation) | Pose bones (when the Animation window shows a clip of a skeleton) | W, E, R: move, rotate, scale the bone |

The points of a selected curve, the ends of a selected link and the joints of the clip's skeleton are also visible with a transform tool, and a click on one picks its tool.

**Esc** or **Q** returns to the transform tool used last (Esc first cancels what the tool is doing, e.g. a shape half drawn), and so does a second click on the active tool. A tool that cannot be used now is greyed out (its tooltip says why), and a group with no usable tool shrinks to one button. The entity gizmo is only there with a transform tool: the other tools own the mouse.

The active tool's **options** (the brush, the layer to paint, the shape to draw) are in a panel at the top right of the Scene view; a click on its title folds it away. They are next to where you work and stay the same whichever entity is selected, so the Inspector keeps showing the selected entity's components.

Only what has a rendering component is drawn (`Model`; terrain and water are drawn by their packages). An entity without one (empty, a sound, an effect, a volume, game logic only) is nothing for the renderer, in the Scene view and in the Game view alike; in the Scene view it has a small icon at its position (a speaker for `AudioEmitter`, a script for the game's C# data, a generic one otherwise), selected with a click like lights and cameras. Icons of entities hidden in the Hierarchy are not drawn; **Gizmos → Show entity icons** (and Preferences) turns them off. `ServerOnly` entities without a model (spawners, start points) stay a purple block with their name (**Gizmos → Show server-only markers**).

A click selects what is under the cursor (icons are above the scene); dragging from empty space selects everything in the rectangle: models by the center of their bounds, the others by their icon. Ctrl or Shift adds to the selection, locked entities are skipped. **F** frames the selected entity, one without a model too.

## Servers: maps and instances

**Window → Server → Instances** shows a server's maps, their running instances (players, entities, awake simulation cells, tick time, memory) and the players in each. Buttons open an instance of a map, lock or close an instance, move a player to another instance or kick them. With package me.auth every player shows their account (name, account id, provider) and can be banned (an hour, a day, a week, a month, forever). The **Server** list at the top chooses whose:

- **Play mode**: the server of play mode. **View** shows an instance in the Hierarchy, the Inspector and the Scene view.
- **Dedicated server**: a server of a game build started with `--admin-port`. Give its address, the admin port and the token, then **Connect**; the window refreshes every second.

A dedicated server's **admin channel** is HTTP on a port of its own, and every request carries its token (`Authorization: Bearer <token>`). The token is the environment variable `ME_ADMIN_TOKEN`, else the first line of `admin.token` next to the server (`--admin-token-file` chooses another file); without either, the server writes a new random token there. By default only this computer can connect; `--admin-bind 0.0.0.0` lets other machines in, so keep the token secret.

```text
MyGameServer.exe --admin-port 7780
curl -H "Authorization: Bearer <token>" http://127.0.0.1:7780/admin
curl -H "Authorization: Bearer <token>" -d "{\"command\": \"create_instance\", \"map\": \"Arena\"}" http://127.0.0.1:7780/admin
```

The server's **console** takes the same commands: `status`, `transfer 3 Dungeon_Crypt` (or `transfer 3 #4`: an instance), `open Arena`, `close #4`, `lock #4` / `unlock #4`, `kick 3 [reason]`, and with package me.auth `sessions`, `ban 3 7d cheating` (a player, or an account id: `ban steam:7656... griefing`; without a duration: forever), `unban steam:7656...`, `bans`; `help`, `quit`. What the code of an instance logs starts with its name (`[Dungeon_Crypt#2] ...`), and in the profiler every instance's tick is a zone of its own (`[Dungeon_Crypt#2] tick`). AI assistants have the same as tools: `list_instances`, `transfer_player`, `create_instance`, `close_instance`, `list_sessions`, `ban_account`, `unban_account`, `list_bans` ([AI assistants](06-ai-assistants.md)).

## The game's icon

**Project Settings → Player → Icon** takes a picture of the project (`.png`, `.jpg`, `.tga`, `.bmp`): square, 256 x 256 pixels or more (512 x 512 is a good size), best a PNG with a transparent background. Under the field you see it as a folder, the taskbar and a title bar show it. The next build makes every size from it:

| Build | Where the icon is |
|---|---|
| Windows | in `<Game>.exe` and `<Game>Server.exe`: Explorer, the taskbar, the window, shortcuts |
| Linux | the window and the taskbar, from `icon.png` next to the game (executables have no icons there; a `.desktop` file you make can name the same picture). On Wayland the desktop must support window icons |
| macOS | the executable in the Finder, and the Dock while the game runs (`icon.png` next to it). The Finder's icon is an extended attribute: before you sign the game with `codesign`, remove it with `xattr -c <Game>` |
| Web | the browser's tab, bookmarks and a phone's home screen (`icon.png` of the site) |

A picture that is not square gets transparent margins, and a smaller one is enlarged (the build says so in the Console). Without an icon the game has the system's own. An AI assistant sets it with `project_settings_set`: section `Player`, `{"icon": "Assets/UI/Icon.png"}`.

Windows remembers icons: if Explorer still shows the old one after a build, press F5 in the folder.

## Undo and redo

**Ctrl+Z** undoes, **Ctrl+Y** (or **Ctrl+Shift+Z**) redoes, in every window that edits something. Each of them has its own history: the scene (Scene view, Hierarchy, Inspector of an entity), every open document (a shader graph, a VFX graph, an animator, an audio event, a UI document, a script in the code editor), the Project window's files, Project Settings (also Input Actions and Maps), Preferences (also AI Assistants), Play settings, Build Settings, the Audio Mixer, the Prefs window and the Inspector of a selected file. The keys go to the window that has the focus; a window without a history of its own (the Console, the Game view) passes them to the scene.

A step is one finished edit: a slider released, a field confirmed, a node dropped, a gizmo let go — not every frame of a drag. **Edit → Undo / Redo** names the step that comes next ("Undo Change “Position”", "Redo Delete Entity") and is greyed out when there is nothing to undo. **Edit → History** (also Window → General → History) lists the steps of the focused window's history; a click on a step goes back (or forward) to it.

While a text field is being typed into, Ctrl+Z undoes the typing inside it; once the field is confirmed, the whole change is one step of the window.

In the Project window, renaming, moving, creating, duplicating and deleting files are steps too. A deleted file waits in the project's trash (`Library/Trash`) as long as its deletion can be undone; when the project closes, the trash goes to the system's recycle bin. Changes made by AI assistants (MCP tools) are steps named after the tool: scene changes in the scene's history, files written, moved or deleted in the Project window's.

Windows that only show or run things (Console, Game view, Network, Events, Instances of a running server, Profiler, Package Manager, Version control, Database) have no history: what they do is not undone.

**Unsaved changes.** Quitting, opening, creating or closing a project, rebuilding the editor and disabling or removing a package ask first when the scene, a script or a document window (a shader graph, an animator, a UI document, an animation, an audio event, ...) has changes that are not saved: **Save all**, **Don't save** or **Cancel**. A game build asks too, because it is made from the files on disk.

**After a crash** the editor offers the unsaved changes back when the project opens: the scene's and those of the document windows and scripts in the code editor. **Restore** opens the files with the changes, still unsaved (Ctrl+Z goes back to what is on disk). How often the copies are made: Edit → Preferences → **Recovery copy of unsaved changes** (they are in `Library/Recovery`).

## Themes

**Edit → Preferences → Appearance**: the theme (the default **Multi**: dark, a blue accent, square everywhere; and Multi Dark, Graphite, Midnight, High Contrast, Light, Classic), font size, interface scale, accent color, rounding, spacing, the inspector's name column and every color. **Corner rounding** sets all corners at once (0 = square everywhere), **Corners** each kind on its own: windows, fields and buttons, tabs, menus / popups / tooltips, slider grabs, scrollbars, chips and badges (e.g. "Server + clients"), graph nodes (Shader Graph, VFX, Terrain Graph, Animator, Audio Designer) and cards and pictures (thumbnails in the Project window, previews). Changes apply at once; **Save as new theme** keeps them as your own theme: a JSON file in the editor's settings folder (`Themes/`, the folder button opens it). Copy such a file to share a theme.

**Fonts**: two rows on the same page choose the **interface font** (windows and menus) and the **code font** (the code editor, version control, shader code; only fonts with equally wide letters are listed). The list has the fonts installed on this computer and DejaVu Sans, which comes with the editor; **Choose a font file...** takes any `.ttf`, `.otf`, `.ttc` or `.otc` file. **Default** is the system's own font (Segoe UI and Consolas on Windows, San Francisco and Menlo on macOS, DejaVu on Linux). The change shows at once and is undone with Ctrl+Z. Letters the chosen font does not have are drawn with DejaVu. Fonts are your own setting, not part of a theme, and game UI in the editor keeps the font it has in a built game. If a font file is gone, the editor uses the default one and says so on this page.

**The rule for extensions (C++):** every rectangle the editor and packages draw takes its rounding from the theme: `ui::rounding(ui::Shape::Frame | Window | Popup | Tab | Grab | Scrollbar | Pill | Node | Card)` from `me/editor/EditorUi.h` (a chip: `ui::rounding(ui::Shape::Pill, height)`, a node on a canvas: `ui::rounding(ui::Shape::Node) * zoom`) or from ImGui's style, never from a number in the code. The `editor_tools_tests` test ("rounding comes from the theme") guards it: a call to `AddRect`, `AddRectFilled`, `PathRect`, `AddImageRounded` or `PushStyleVar(ImGuiStyleVar_*Rounding)` with a number other than 0 in its rounding argument fails. A deliberate exception (the shape of an icon, say) gets a `rounding-ok` comment with the reason on the same or the previous line. C# windows (`Gui`) draw with the editor's widgets, so they get the theme's rounding by themselves.

The same goes for **colors**: windows of the editor and of packages take them from the theme through `me/editor/Colors.h`, never from a number in the code. `ui::color(ui::Role::...)` is for meanings many windows share (an error, a warning, selection, a grid line, a canvas), `ui::hueColor` / `ui::hueFill(ui::Hue::...)` for families told apart by color (the type of an asset, the category of a node), `ui::seriesColor(n)` for series, `ui::portColor` and `ui::syntaxColor` for the port types of graphs and the tokens of code, and `ui::overlayColor` for what is drawn over the game's picture in the Scene view (it does not follow the theme, because the picture does not either). A color that is data (a light's color, a material's swatch) stays what the data says. The `editor_style_tests` test, run at every build, guards it: a new `IM_COL32(...)` in `editor/` or `packages/*/editor/` fails the build (the allowed exceptions are in `tests/editor_style_baseline.txt`).

## Extending the editor in C#

Editor code goes into `Scripts/Editor` (or `Packages/<id>/Scripts/Editor` in a package). It compiles into `Game.Editor.dll`, which only the editor loads: it may reference everything of the game, and the game never contains it. Create a file with **Create → C# Editor Window** or **C# Component Inspector** in the Project window (the editor creates `Scripts/Editor/Game.Editor.csproj` the first time). The API is in the namespace `MultiEngine.Editor`.

### Windows

```csharp
using MultiEngine;
using MultiEngine.Editor;

[EditorWindow("Tools/Level Tools", Width = 380, Height = 420)]
public sealed class LevelTools : EditorWindow
{
    AssetRef _prefab;
    int _count = 8;

    protected override WindowUndo UndoMode => WindowUndo.Scene;  // Ctrl+Z here: the scene (see Undo below)

    protected override void OnGui()
    {
        Gui.AssetField("Prefab", ref _prefab, AssetKind.Prefab);
        Gui.Slider("Count", ref _count, 1, 50);
        if (Gui.Button($"Place {_count}", Icon.Plus) && EditorScene.World is { } world)
        {
            for (int i = 0; i < _count; i++) world.Instantiate(_prefab, new(i * 2, 0, 0));
            EditorScene.MarkChanged();  // one undo step
        }
    }
}
```

The window docks and tabs like the editor's own, uses the theme, opens from its menu path (or `EditorWindow.Open<LevelTools>()`), and stays open across script builds and editor restarts. The path's first part is a menu of the menu bar (File, Edit, Assets, Entity, Component, Window, Tools, Help) or a new one of your own.

### Gui

`Gui` draws with the editor's widgets in immediate mode: call it every frame for what is visible; fields take the value by `ref` and return `true` when it changed. Fields with a name line up in two columns like the inspector.

| Group | Functions |
|---|---|
| text | `Label`, `DimLabel`, `Paragraph` (wraps), `Hint`, `Header`, `HelpBox(text, MessageKind)`, `Tooltip` |
| layout | `Separator`, `Space`, `SameLine`, `BeginHorizontal`/`EndHorizontal`, `Indent`, `BeginDisabled`/`EndDisabled`, `BeginScroll`/`EndScroll`, `PushId`/`PopId`, `AvailableWidth` |
| buttons | `Button(label, icon, width)`, `ToggleButton`, `IconButton`, `Selectable`, `Foldout` (a section header) |
| fields | `Field` (bool, int, float, string, `Vector3`, enums), `Slider`, `Dropdown`, `ColorField`, `AssetField(label, ref asset, kinds)`, `EntityField` |
| pictures | `AssetPreview(asset, size)` (the thumbnail), `ProgressBar` |

Icons (`Icon.Plus`, `Icon.Prefab`, ...) are the editor's own.

### Undo

Every window that edits data says how Ctrl+Z follows it, and its field edits become undo steps by themselves (one per finished edit, named after the field). Three cases:

- **The window edits the scene**: return `WindowUndo.Scene` from `UndoMode` and call `EditorScene.MarkChanged()` after changing the world (as `LevelTools` above). Ctrl+Z in the window undoes the scene's steps.
- **The window edits its own data** (a list in a file, settings of a tool): override `CaptureUndoState` and `RestoreUndoState`. The editor keeps the state after every finished edit and gives it back on Ctrl+Z / Ctrl+Y:

```csharp
using System.Text.Json;
using MultiEngine.Editor;

[EditorWindow("Tools/Waves")]
public sealed class WaveEditor : EditorWindow
{
    List<Wave> _waves = Wave.Load();
    string _filter = "";

    protected override void OnGui()
    {
        using (Undo.Ignore()) Gui.Field("Search", ref _filter);   // not data: no undo step
        foreach (var wave in _waves.Where(w => w.Name.Contains(_filter)))
            if (Gui.Field(wave.Name, ref wave.Count)) Wave.Save(_waves);   // a step when the field is confirmed
        if (Gui.Button("Add wave", Icon.Plus))
        {
            _waves.Add(new Wave());
            Wave.Save(_waves);
            Undo.MarkChanged("Add Wave");   // a change made by code: a step with this name
        }
    }

    protected override string? CaptureUndoState() => JsonSerializer.Serialize(_waves);

    protected override void RestoreUndoState(string state)
    {
        _waves = JsonSerializer.Deserialize<List<Wave>>(state)!;
        Wave.Save(_waves);   // undo applies like an edit would
    }
}
```

- **The window edits nothing undo should follow** (a viewer, a search, buttons that run actions): return `WindowUndo.None` from `UndoMode`.

A window that says nothing and changes a value is reported by Debug builds of the editor (a warning in the Console, once per window), and `build.bat test` opens every window, changes a value in each and checks that Ctrl+Z undoes it and Ctrl+Y redoes it.

### The editor's state

| Class | What |
|---|---|
| `EditorScene` | `World` (the edited scene, null while playing), `ViewedWorld`, `IsPlaying`, `MarkChanged()` (undo step + unsaved), `CreateEntity(name)`, `Instantiate(prefab, position)` |
| `EditorSelection` | `Entity`, `Entities`, `Select(...)`, `AssetPath` |
| `EditorAssets` | `PathOf(asset)`, `Find(path)`, `All(kinds)`, `ProjectFolder`; files of the game's own data under `Assets/`: `WriteText(path, content, out error)` (creates or overwrites, returns the asset), `Delete(path, out error)`, `Move(path, to, out error)` (ids stay), `Refresh()`, `Open(path)` (as a double click in the Project window), `Select(path)` |
| `EditorApplication` | `IsEditor`, `FocusWindow(id)` |
| `Undo` | `Ignore()` (fields that are not data), `MarkChanged(stepName)` (a change of the window's own data made by code) |
| `AnimationPreview` (package me.animation) | a 3D preview in the window: posed models, models on bones, lines and capsules over it, `SaveImage` |

Engine components without a C# type are added by name: `world.Add(entity, "MultiEngine.ServerOnly")`.

### Menu items and toolbar buttons

```csharp
public static class GameplayEntities
{
    // also in the Hierarchy's + menu and right-click menu
    [MenuItem("Entity/Gameplay/Spawner", EditModeOnly = true)]
    public static void CreateSpawner()
    {
        var e = EditorScene.CreateEntity("Spawner");
        EditorScene.World!.Add(e, "MultiEngine.ServerOnly");
        EditorScene.World!.Add(e, new Spawner());
        EditorScene.MarkChanged();
    }

    // a button in the Scene view's toolbar ("Scene", "Game", "Hierarchy" or "Project")
    [ToolbarItem("Scene")]
    public static void DropToGround()
    {
        if (Gui.IconButton("ground", Icon.Up, "Put the selection on the ground") && EditorScene.World is { } world)
        {
            foreach (var e in EditorSelection.Entities) world.Get<Transform>(e).Position.Y = 0;
            EditorScene.MarkChanged();
        }
    }
}
```

### Inspectors

```csharp
public sealed class SpawnerInspector : ComponentInspector<Spawner>
{
    public override void OnGui()
    {
        ref var s = ref Component;        // write to it: the editor notices the change (undo, save)
        Gui.AssetPreview(s.Prefab, 56);
        if (Gui.Button("Double")) s.MaxAlive *= 2;
    }
    // public override bool ReplaceDefaultFields => true;   // only OnGui, without the usual fields
}
```

The inspector is drawn above the component's usual fields, for every entity with that component (scenes, prefabs, play mode).

### Project Settings pages

The game's own settings (a default server address, limits, what play mode does) get a page in Edit → Project Settings, after the engine's pages. The page edits a section of its own, `ProjectSettings/<Section>.json`:

```csharp
// Scripts/Editor/GameSettingsPage.cs
[ProjectSettingsPage("My Game", Section = "Game")]   // the page's name, the file ProjectSettings/Game.json
public sealed class GameSettingsPage : ProjectSettingsPage
{
    public override IReadOnlyCollection<string> ServerOnly => ["admin.password"];   // left out of client builds

    protected override void OnGui()
    {
        Gui.Header("Characters");
        int max = Get("characters.maxPerAccount", 4);                 // a dotted path into the section
        if (Gui.Slider("Characters per account", ref max, 1, 20)) Set("characters.maxPerAccount", max);
        string address = Get("server.defaultAddress", "127.0.0.1:7777");
        if (Gui.Field("Server address", ref address)) Set("server.defaultAddress", address.Trim());
    }
}
```

- `Settings` is the section as JSON; `Get`, `Set` and `Remove` read and change it by a dotted path. The editor sees a change after `OnGui`, writes the file when the edit is finished and Edit → Undo takes it back, like the engine's pages.
- The section is also what `project_settings_get` / `project_settings_set` (AI assistants) read and change, so a value can be set either way.
- The page goes away while the scripts are rebuilt and comes back with the new code. The engine's sections (Player, Network, ...) cannot be a page's section.
- The game reads the values in every process (play mode, the dedicated server, the client) with `ProjectSettings`:

```csharp
int max = ProjectSettings.Get("Game", "characters.maxPerAccount", 4);   // the default when the key is missing
JsonObject? all = ProjectSettings.Section("Game");                       // a copy of the whole section
```

Game builds carry every section to the server and the client. The client's copy leaves out the keys a page lists in `ServerOnly` (a key inside an object, or a whole object): secrets and server rules stay on the server.

### C++ packages

A package's editor library (`EditorPackage`, see Packages) has the same possibilities in C++: menus, windows, inspector widgets (`customizeField`, `drawComponentExtras`), scene drawing, tools of the Scene view's palette (`registerPaletteTools`, `me/editor/SceneTools.h`: an id, a group, an icon, when it is available, activate / deactivate, the per-frame scene call and its options panel) and asset importers. `me/editor/EditorUi.h` has the editor's building blocks (icons, toolbars, property grid, section headers, help boxes, themes), so a package's windows look like the editor's.

**Undo.** `me/editor/Undo.h`: the editor's undo service (`EditorContext::undo()`) handles Ctrl+Z / Ctrl+Y for every window, so a package never checks those keys itself. A window binds an undo stack while it draws (between `ImGui::Begin` and `ImGui::End`, before its widgets); edits of any widget in it (ImGui's, `ui::`'s) are noticed by themselves and become one step when the interaction ends. A clicked button or menu item that changed the window's data becomes a step too, named after its label; `changed("...")` gives a step a better name. The simplest stack only captures and restores the window's data:

```cpp
#include "me/editor/Undo.h"

class MixerWindow {
    Mixer mixer_ = Mixer::load();
    char filter_[64] = {};
    me::editor::SnapshotUndo undo_{"Mixer", [this] { return mixer_.toJson(); },
                                   [this](const nlohmann::json& j) { mixer_ = Mixer::fromJson(j); mixer_.save(); }};

public:
    void draw(me::editor::EditorContext& context) {
        if (ImGui::Begin("Mixer###Mixer")) {
            context.undo().bind(undo_);  // edits here and Ctrl+Z while it has the focus: undo_
            {
                me::editor::UndoService::Ignore notData;  // a search field: not an undo step
                ImGui::InputText("Search", filter_, sizeof(filter_));
            }
            if (me::editor::ui::sliderFloat("Master", &mixer_.master, -40, 12)) mixer_.save();  // a step when released
            if (ImGui::Button("Reset")) {
                mixer_ = Mixer{};
                mixer_.save();
                undo_.changed("Reset Mixer");  // a change made by code: a step with this name
            }
        }
        ImGui::End();
    }
};
```

Other cases: `bindNone()` for a window that edits nothing undo follows (views, actions); `bindShared("scene")`, `bindShared("projectSettings")` or `bindShared("preferences")` for a window that edits the same data as the editor's own windows; a document editor keeps one `SnapshotUndo` per document (`AssetDocument` does it for one asset file). Large data with its own efficient steps (terrain strokes, modeled meshes) derives from `UndoStack` or joins the scene's steps with `addUndoParticipant`. A window that edits without any of these is reported by Debug builds (once per window) and fails the editor's undo test (`editor.exe --self-test undo`, part of `build.bat test`). `wantsShortcuts()` still keeps Ctrl+S, F2, ... away from the scene while a package's window has the focus, but no longer covers Ctrl+Z / Ctrl+Y; `JsonUndo` stays for older packages (use `SnapshotUndo`).

**Importers on a worker.** While a project opens, the importers of packages that allow it run on a worker thread. The package returns `true` from `importsOnWorker()` and splits its import in two: `importAssetsWork(assets, force)` does only file work (no renderer, no UI, no `EditorContext` calls except `assets()`; the editor calls nothing else of the package meanwhile), and `assetsImported(ids)` gets the ids it returned on the main thread (previews, open editors). `importAssets()` stays the one-call version used at other times. A package without the split imports on the main thread, one package per frame.

**Long operations.** `me/editor/EditorTask.h` describes an operation as a list of steps: a `Worker` step runs on a worker thread (only on data the main thread does not use meanwhile), a `Main` step on the main thread, slice by slice (it returns `More` while it has work left, or `Wait` to come back next frame). `pump(budget)` once per frame does as much as fits the budget; the task reports progress, the current step, step timings and an error (`fail`), and handles cancelling. Opening a project works this way; use the same mechanism for anything that can take longer than a frame (opening a large map, an import, a bake).

### Why the editor itself is not a package

The editor's frame — docking, Scene and Game views, Hierarchy, Inspector, Project window, play mode — is what everything else plugs into, so it stays part of the engine. Everything around it is open: packages (C++ and C#) and the game's `Scripts/Editor` add windows, menus, toolbar buttons, inspectors and themes, and a package can carry editor tools for every project that installs it.
