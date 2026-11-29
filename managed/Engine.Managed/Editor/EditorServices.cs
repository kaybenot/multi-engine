using System.Numerics;

namespace MultiEngine.Editor;

/// <summary>The scene open in the editor (edit mode) and play mode, for editor extensions.</summary>
public static unsafe class EditorScene
{
    /// <summary>True while play mode runs.</summary>
    public static bool IsPlaying => EditorNative.Require()->IsPlaying() != 0;

    /// <summary>
    /// The scene being edited, or null while play mode runs. Change it like game code
    /// (<c>World.Get&lt;T&gt;(e)</c>, <c>Add</c>, <c>Destroy</c>), then call <see cref="MarkChanged"/>
    /// so the change can be undone and saved.
    /// </summary>
    public static World? World
    {
        get
        {
            void* w = EditorNative.Require()->EditWorld();
            return w == null ? null : new World(w);
        }
    }

    /// <summary>The world the Scene view and the Inspector show: the edited scene, or in play mode the server or a client.</summary>
    public static World? ViewedWorld
    {
        get
        {
            void* w = EditorNative.Require()->ViewedWorld();
            return w == null ? null : new World(w);
        }
    }

    /// <summary>Records the changes made to <see cref="World"/> as one undo step (Ctrl+Z) and marks the scene unsaved.</summary>
    public static void MarkChanged() => EditorNative.Require()->MarkSceneChanged();

    /// <summary>A new entity (Transform + Name) in front of the Scene view's camera, selected, in the Hierarchy's selected folder.</summary>
    public static EntityId CreateEntity(string name)
    {
        using var n = new U8(name);
        return new EntityId(EditorNative.Require()->CreateEntity(n.Ptr));
    }

    /// <summary>An instance of a prefab (or a model) at a position of the edited scene.</summary>
    public static EntityId Instantiate(AssetRef prefab, Vector3 position, float yaw = 0)
    {
        var world = World ?? throw new InvalidOperationException("The scene cannot be changed while play mode runs.");
        var e = world.Instantiate(prefab, position, yaw);
        MarkChanged();
        return e;
    }
}

/// <summary>What is selected in the editor.</summary>
public static unsafe class EditorSelection
{
    /// <summary>The entity in the Inspector (the last one selected), or none.</summary>
    public static EntityId Entity
    {
        get
        {
            var all = Entities;
            return all.Count == 0 ? default : all[^1];
        }
    }

    /// <summary>Every selected entity (Ctrl / Shift + click in the Hierarchy), the Inspector's one last.</summary>
    public static IReadOnlyList<EntityId> Entities
    {
        get
        {
            var api = EditorNative.Require();
            uint count = api->Selection(null, 0);
            if (count == 0) return Array.Empty<EntityId>();
            var ids = new uint[count];
            fixed (uint* p = ids) count = api->Selection(p, count);
            var result = new EntityId[Math.Min(count, (uint)ids.Length)];
            for (int i = 0; i < result.Length; i++) result[i] = new EntityId(ids[i]);
            return result;
        }
    }

    /// <summary>Selects entities (the last one goes to the Inspector); none = nothing selected.</summary>
    public static void Select(params EntityId[] entities)
    {
        var ids = new uint[entities.Length];
        for (int i = 0; i < ids.Length; i++) ids[i] = entities[i].Value;
        fixed (uint* p = ids) EditorNative.Require()->Select(p, (uint)ids.Length);
    }

    /// <summary>The file selected in the Project window ("Assets/Prefabs/Goblin.prefab"), or null.</summary>
    public static string? AssetPath
    {
        get
        {
            string? path = EditorNative.String(EditorNative.Require()->SelectedAsset());
            return string.IsNullOrEmpty(path) ? null : path;
        }
    }
}

/// <summary>
/// The project's files (assets) for editor extensions: finding them and, for the game's own data files, creating,
/// writing, moving and deleting them the way the Project window does (asset ids and <c>.meta</c> files stay right).
/// </summary>
/// <remarks>
/// Paths are relative to the project and must be inside <c>Assets/</c> (or <c>Audio/</c>). Game code reads the files
/// with <see cref="Assets"/> (<see cref="Assets.ReadText"/>, <see cref="Assets.All"/>).
/// </remarks>
/// <example>
/// <code>
/// // a window that keeps one JSON file per item in Assets/Items
/// AssetRef item = EditorAssets.WriteText("Assets/Items/Sword.json", json, out string? error);
/// if (!item.IsValid) Gui.HelpBox(error!, MessageKind.Error);
/// ...
/// EditorAssets.Delete("Assets/Items/Sword.json", out _);   // Ctrl+Z in the Project window brings it back
/// </code>
/// </example>
public static unsafe class EditorAssets
{
    /// <summary>
    /// Creates or overwrites a text file under <c>Assets/</c> (folders on the way are created) and returns its asset;
    /// <see cref="AssetRef.None"/> with <paramref name="error"/> set when it cannot (outside <c>Assets/</c>, C# code,
    /// a folder of that name, the disk).
    /// </summary>
    /// <remarks>
    /// A new file is an undo step of the Project window. Writing an existing file is not: a window that edits files
    /// keeps its own undo (<see cref="EditorWindow.UndoMode"/>, <see cref="EditorWindow.CaptureUndoState"/>).
    /// </remarks>
    /// <param name="path">The file relative to the project ("Assets/Items/Sword.json").</param>
    /// <param name="content">The whole content (written as UTF-8).</param>
    /// <param name="error">Why it failed, or null.</param>
    public static AssetRef WriteText(string path, string content, out string? error)
    {
        using var p = new U8(path);
        using var c = new U8(content ?? "");
        byte* why = null;
        ulong id = EditorNative.Require()->WriteAsset(p.Ptr, c.Ptr, &why);
        error = id != 0 ? null : EditorNative.String(why) ?? "failed";
        return new AssetRef(id);
    }

    /// <summary>
    /// Deletes a file or folder under <c>Assets/</c> with its <c>.meta</c>, as Delete in the Project window does: an
    /// undo step there (Ctrl+Z in the Project window brings it back). False with <paramref name="error"/> set when it cannot.
    /// </summary>
    /// <param name="path">The file or folder relative to the project.</param>
    /// <param name="error">Why it failed, or null.</param>
    public static bool Delete(string path, out string? error)
    {
        using var p = new U8(path);
        byte* why = null;
        bool ok = EditorNative.Require()->DeleteAsset(p.Ptr, &why) != 0;
        error = ok ? null : EditorNative.String(why) ?? "failed";
        return ok;
    }

    /// <summary>
    /// Moves or renames a file or folder under <c>Assets/</c>; asset ids stay the same, so references keep working.
    /// False with <paramref name="error"/> set when it cannot (the target exists, another extension, outside <c>Assets/</c>).
    /// </summary>
    /// <param name="path">The file or folder relative to the project.</param>
    /// <param name="to">The new path, or an existing folder to move it into.</param>
    /// <param name="error">Why it failed, or null.</param>
    public static bool Move(string path, string to, out string? error)
    {
        using var p = new U8(path);
        using var t = new U8(to);
        byte* why = null;
        bool ok = EditorNative.Require()->MoveAsset(p.Ptr, t.Ptr, &why) != 0;
        error = ok ? null : EditorNative.String(why) ?? "failed";
        return ok;
    }

    /// <summary>Reads the project's folders again and imports what changed (after files were changed without these functions).</summary>
    public static void Refresh() => EditorNative.Require()->RefreshAssets();

    /// <summary>
    /// Opens a file the way a double click in the Project window does: a scene opens, an action, a UI document, a shader
    /// graph or an animation goes to its editor, a prefab or a material to the Inspector. False when the file does not exist.
    /// </summary>
    /// <param name="path">The file relative to the project.</param>
    public static bool Open(string path)
    {
        using var p = new U8(path);
        return EditorNative.Require()->OpenAsset(p.Ptr) != 0;
    }

    /// <summary>Opens an asset in its editor (<see cref="Open(string)"/>). False when it does not exist.</summary>
    /// <param name="asset">The asset.</param>
    public static bool Open(AssetRef asset) => PathOf(asset) is { } path && Open(path);

    /// <summary>Shows a file in the Project window and selects it (a folder: opens it there). False when it does not exist.</summary>
    /// <param name="path">The file or folder relative to the project.</param>
    public static bool Select(string path)
    {
        using var p = new U8(path);
        return EditorNative.Require()->SelectAsset(p.Ptr) != 0;
    }

    /// <summary>The project's folder (absolute).</summary>
    public static string ProjectFolder => EditorNative.String(EditorNative.Require()->ProjectFolder()) ?? "";

    /// <summary>The file of an asset relative to the project ("Assets/Models/Tree.fbx"), or null if it does not exist.</summary>
    public static string? PathOf(AssetRef asset)
    {
        string? path = EditorNative.String(EditorNative.Require()->AssetPath(asset.Id));
        return string.IsNullOrEmpty(path) ? null : path;
    }

    /// <summary>The asset of a file relative to the project ("Assets/Prefabs/Goblin.prefab"), or <see cref="AssetRef.None"/>.</summary>
    public static AssetRef Find(string path)
    {
        using var p = new U8(path);
        return new AssetRef(EditorNative.Require()->AssetByPath(p.Ptr));
    }

    /// <summary>Every asset of the given kinds (none = all).</summary>
    public static IReadOnlyList<AssetRef> All(params AssetKind[] kinds)
    {
        var api = EditorNative.Require();
        uint mask = Gui.KindMask(kinds);
        uint count = api->ListAssets(mask, null, 0);
        var ids = new ulong[count];
        fixed (ulong* p = ids) count = api->ListAssets(mask, p, count);
        var result = new AssetRef[Math.Min(count, (uint)ids.Length)];
        for (int i = 0; i < result.Length; i++) result[i] = new AssetRef(ids[i]);
        return result;
    }
}

/// <summary>How Ctrl+Z / Ctrl+Y follow an <see cref="EditorWindow"/> (<see cref="EditorWindow.UndoMode"/>).</summary>
public enum WindowUndo
{
    /// <summary>The window's own state when it overrides <see cref="EditorWindow.CaptureUndoState"/>; otherwise not said (Debug builds of the editor warn about edits).</summary>
    Auto,
    /// <summary>The window's own state: <see cref="EditorWindow.CaptureUndoState"/> and <see cref="EditorWindow.RestoreUndoState"/>.</summary>
    Own,
    /// <summary>The window changes the scene: its edits and Ctrl+Z in it are the scene's undo steps.</summary>
    Scene,
    /// <summary>The window changes nothing undo should follow (searches, view options, actions).</summary>
    None,
}

/// <summary>
/// Undo / redo of the editor for C# editor code. Edits of <see cref="Gui"/> fields are noticed by themselves: the
/// window's undo (<see cref="EditorWindow.UndoMode"/>) gets one step per finished edit, named after the field.
/// </summary>
public static unsafe class Undo
{
    /// <summary>
    /// Fields drawn inside the returned scope change nothing undo should follow (a search field, a filter):
    /// <c>using (Undo.Ignore()) _filter = Gui.TextField("Search", _filter);</c>
    /// </summary>
    public static IgnoreScope Ignore()
    {
        EditorNative.Require()->UndoIgnore(1);
        return new IgnoreScope();
    }

    /// <summary>
    /// The window's own data was changed by code (a button that adds a row, not a field): one undo step named
    /// <paramref name="stepName"/>, which ends when the interaction does. For windows with their own undo state.
    /// </summary>
    public static void MarkChanged(string stepName)
    {
        using var n = new U8(stepName);
        EditorNative.Require()->UndoChanged(n.Ptr);
    }

    /// <summary>The end of an <see cref="Ignore"/> scope.</summary>
    public readonly struct IgnoreScope : IDisposable
    {
        /// <summary>Ends the scope.</summary>
        public void Dispose()
        {
            var api = EditorNative.Api;
            if (api != null) api->UndoIgnore(0);
        }
    }
}

/// <summary>The editor itself.</summary>
public static unsafe class EditorApplication
{
    /// <summary>True inside the Multi Engine editor (false in games, servers and tests).</summary>
    public static bool IsEditor => EditorNative.Api != null;

    /// <summary>
    /// Opens (or brings to front) one of the editor's windows by its id: "Hierarchy", "Inspector",
    /// "Content" (Project), "Console", "Viewport" (Scene), "Game", "Preferences", "ProjectSettings", ...
    /// </summary>
    public static void FocusWindow(string id)
    {
        using var i = new U8(id);
        EditorNative.Require()->FocusWindow(i.Ptr);
    }
}
