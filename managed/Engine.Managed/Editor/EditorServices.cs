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

/// <summary>The project's files (assets) for editor extensions.</summary>
public static unsafe class EditorAssets
{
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
