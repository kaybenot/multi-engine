using System.Text;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>
/// The project's files as the running game sees them: which assets there are, where they are and what the
/// text ones hold. Read-only, the same in every process: play mode, the dedicated server and the game client
/// (a build carries the project's <c>Assets/</c> in its <c>Content</c> folder).
/// </summary>
/// <remarks>
/// <para>Made for data the game defines itself: one JSON file per item, quest or recipe in a folder under
/// <c>Assets/</c>, edited in a window of the game's editor code (<see cref="Editor.EditorAssets"/> creates,
/// writes and deletes such files). The file's <see cref="AssetRef"/> is a stable id for it: it survives
/// renames and moves, fits into components, messages and the database.</para>
/// <para>Text assets (<see cref="AssetKind.Text"/>: .txt, .json, .csv, .xml, .md) reach players' computers
/// with the client: keep secrets and server-only rules in project settings marked server-only
/// (<see cref="Editor.ProjectSettingsPage.ServerOnly"/>) or in the server's code.</para>
/// <para>Reading goes to the disk every time: read once and keep the result (a static table is fine: it
/// holds content, not game state).</para>
/// </remarks>
/// <example>
/// <code>
/// // Assets/Items/*.json -> a table of item definitions, on the server and on every client
/// foreach (AssetRef file in Assets.All(AssetKind.Text, "Assets/Items"))
/// {
///     string? json = Assets.ReadText(file);
///     if (json is null) continue;
///     var item = JsonSerializer.Deserialize&lt;ItemDefinition&gt;(json);
///     table[file] = item;
/// }
/// </code>
/// </example>
public static unsafe class Assets
{
    /// <summary>True when the project has the asset.</summary>
    /// <param name="asset">The asset.</param>
    public static bool Exists(AssetRef asset) => KindOf(asset) != 0;

    /// <summary>The kind of an asset (by its file's extension); 0 when the project has no such asset.</summary>
    /// <param name="asset">The asset.</param>
    public static AssetKind KindOf(AssetRef asset)
    {
        var api = Native.Api;
        if (api == null || !asset.IsValid) return 0;
        return (AssetKind)api->AssetType(asset.Id);
    }

    /// <summary>The asset's file relative to the project ("Assets/Items/Sword.json"), or null when it does not exist.</summary>
    /// <param name="asset">The asset.</param>
    public static string? PathOf(AssetRef asset)
    {
        var api = Native.Api;
        if (api == null || !asset.IsValid) return null;
        uint length = api->AssetPath(asset.Id, null, 0);
        if (length == 0) return null;
        var buffer = new byte[length];
        fixed (byte* p = buffer) length = Math.Min(api->AssetPath(asset.Id, p, (uint)buffer.Length), (uint)buffer.Length);
        return Encoding.UTF8.GetString(buffer, 0, (int)length);
    }

    /// <summary>The asset of a file relative to the project ("Assets/Items/Sword.json"), or <see cref="AssetRef.None"/>.</summary>
    /// <param name="path">The file, relative to the project; upper and lower case do not matter on Windows.</param>
    public static AssetRef Find(string path)
    {
        var api = Native.Api;
        if (api == null || string.IsNullOrEmpty(path)) return AssetRef.None;
        using var p = new Utf8String(path);
        return new AssetRef(api->AssetByPath(p.Ptr));
    }

    /// <summary>
    /// Every asset of a kind, sorted by path; with <paramref name="folder"/> only the ones in that folder and the
    /// folders in it.
    /// </summary>
    /// <param name="kind">The kind of files.</param>
    /// <param name="folder">A folder relative to the project ("Assets/Items"); empty: the whole project.</param>
    public static IReadOnlyList<AssetRef> All(AssetKind kind, string folder = "")
    {
        var api = Native.Api;
        if (api == null) return Array.Empty<AssetRef>();
        using var f = new Utf8String(folder ?? "");
        uint count = api->AssetsList((int)kind, f.Ptr, null, 0);
        if (count == 0) return Array.Empty<AssetRef>();
        var ids = new ulong[count];
        fixed (ulong* p = ids) count = Math.Min(api->AssetsList((int)kind, f.Ptr, p, count), (uint)ids.Length);
        var result = new AssetRef[count];
        for (int i = 0; i < result.Length; i++) result[i] = new AssetRef(ids[i]);
        return result;
    }

    /// <summary>
    /// The content of a text asset (<see cref="AssetKind.Text"/>: .txt, .json, .csv, .xml, .md; UTF-8), or null
    /// when the asset does not exist, is of another kind or cannot be read.
    /// </summary>
    /// <param name="asset">The text asset.</param>
    public static string? ReadText(AssetRef asset)
    {
        var api = Native.Api;
        if (api == null || !asset.IsValid) return null;
        long length = api->AssetReadText(asset.Id, null, 0);
        if (length < 0) return null;
        if (length == 0) return "";
        var buffer = new byte[length];
        long read;
        fixed (byte* p = buffer) read = api->AssetReadText(asset.Id, p, buffer.LongLength);
        if (read < 0) return null;
        return Encoding.UTF8.GetString(buffer, 0, (int)Math.Min(read, buffer.LongLength));
    }

    /// <summary>
    /// Loads assets before they are needed: a boss before its door opens, the houses of the next street. A prefab brings
    /// everything it refers to. When the task ends they are ready to be used without a hitch: read, and on a client also on the
    /// graphics card with their materials compiled; collision shapes are made too.
    /// </summary>
    /// <param name="assets">What to load. Assets the project does not have, or that fail to load, hold nothing up.</param>
    /// <returns>Keeps them in memory: dispose it when they are not needed any more.</returns>
    /// <exception cref="InvalidOperationException">Not in a world's code.</exception>
    /// <example>
    /// <code>
    /// _boss = await Assets.PreloadAsync(prefabs.Dragon, textures.Arena);
    /// </code>
    /// </example>
    public static Task<AssetPreload> PreloadAsync(params AssetRef[] assets) => LoadingWork.WhenReady(Preload(assets));

    /// <summary>As <see cref="PreloadAsync"/>, without waiting: <see cref="AssetPreload.Progress"/> says how far it is.</summary>
    /// <param name="assets">What to load.</param>
    /// <returns>Keeps them in memory: dispose it when they are not needed any more.</returns>
    /// <exception cref="InvalidOperationException">Not in a world's code.</exception>
    /// <example>
    /// <code>
    /// await LoadingScreen.Run("@loading.arena", async load =&gt;
    /// {
    ///     _arena = Assets.Preload(prefabs.Arena);
    ///     while (!_arena.IsReady) { load.Progress = _arena.Progress; await Work.NextFrame(); }
    /// });
    /// </code>
    /// </example>
    public static AssetPreload Preload(params AssetRef[] assets)
    {
        ArgumentNullException.ThrowIfNull(assets);
        var world = WorldContext.Current ?? throw new InvalidOperationException("Assets.Preload belongs to a world: call it in the code of a system");
        var ids = new ulong[assets.Length];
        for (int i = 0; i < ids.Length; i++) ids[i] = assets[i].Id;
        fixed (ulong* p = ids)
            return new AssetPreload(Native.Api->PreloadBegin(world is ClientContext ? (void*)world.NativeHost : null,
                                                             world is ClientContext ? null : (void*)world.NativeHost, p, ids.Length));
    }
}

/// <summary>Assets kept in memory ahead of their use (<see cref="Assets.PreloadAsync"/>, <see cref="Maps.PreloadAsync"/>).
/// The engine lets go of them when the world whose code asked ends.</summary>
public sealed unsafe class AssetPreload : IDisposable
{
    private ulong _id;
    private float _progress;

    internal AssetPreload(ulong id) => _id = id;

    /// <summary>How far it is, 0..1. Asking moves it on (the part that needs this thread): ask once a frame until it is ready.</summary>
    public float Progress
    {
        get
        {
            if (_id != 0 && _progress < 1f) _progress = Math.Max(_progress, Native.Api->PreloadProgress(_id));
            return _progress;
        }
    }

    /// <summary>Everything is ready, or could not be loaded.</summary>
    public bool IsReady => Progress >= 1f;

    /// <summary>Lets go of the assets: they stay in memory only while something uses them.</summary>
    public void Dispose()
    {
        if (_id != 0) Native.Api->PreloadEnd(_id);
        _id = 0;
        _progress = 1f;
    }
}
