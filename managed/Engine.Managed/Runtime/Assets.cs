using System.Text;
using MultiEngine.Interop;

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
}
