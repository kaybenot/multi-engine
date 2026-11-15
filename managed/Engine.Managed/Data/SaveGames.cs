using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine;

/// <summary>A saved game in a slot (<see cref="SaveGames.List"/>).</summary>
/// <param name="Slot">The slot's name (what <see cref="SaveGames.SaveAsync"/> got).</param>
/// <param name="Title">What the game called it (<see cref="SaveOptions.Title"/>), or "".</param>
/// <param name="Date">When it was saved (UTC).</param>
/// <param name="Map">The map the player was in.</param>
/// <param name="SimulationTime">How long the game had run, in simulated seconds.</param>
/// <param name="HasThumbnail">It has a picture (<see cref="SaveGames.Thumbnail"/>).</param>
/// <param name="SameVersion">It was saved with the same components as the running game. False: another version of the
/// game; loading matches fields by name (missing ones get their defaults) and logs warnings.</param>
public sealed record SaveGameInfo(string Slot, string Title, DateTime Date, string Map, double SimulationTime, bool HasThumbnail, bool SameVersion);

/// <summary>Extra data of a saved game (<see cref="SaveGames.SaveAsync"/>).</summary>
/// <example>
/// <code>
/// await SaveGames.SaveAsync("slot1", new SaveOptions { Title = "Chapter 2: the mines", Thumbnail = png });
/// </code>
/// </example>
public sealed class SaveOptions
{
    /// <summary>A name for people (the load menu), e.g. the chapter or the place.</summary>
    public string? Title { get; init; }
    /// <summary>A picture for the load menu: PNG bytes, e.g. a small screenshot the client sent with its save request.</summary>
    public byte[]? Thumbnail { get; init; }
}

/// <summary>
/// Saved games in slots: the whole state of the server in one file per slot. A save keeps every map instance
/// (all entities with their ids and components), the global world of <see cref="GlobalSystem"/>s, which player
/// owns what and which entity is their character, and the simulated time. Loading puts all of it back and every
/// player gets their character again (<see cref="ServerSystem.OnPlayerArrived"/> instead of
/// <see cref="ServerSystem.OnPlayerConnected"/>).
/// </summary>
/// <remarks>
/// <para><b>Where:</b> <c>Saves/&lt;slot&gt;.mesave</c> next to the player's Prefs (their user folder), in the
/// game's <c>Saved/</c> for a portable game or a dedicated server, <c>Saved/SaveGames</c> of the project in the
/// editor (<see cref="Folder"/>). Each save is written atomically and the previous one is kept as <c>.bak</c>: a
/// damaged file loads the previous version.</para>
/// <para><b>What not:</b> <see cref="TransientAttribute"/> on a component or field (momentary state, caches);
/// client-side state (UI, ClientOnly entities: the client builds them again); players' Prefs.</para>
/// <para><b>Local games:</b> <c>Session.StartLocal(new LocalGame { Save = "slot1" })</c> continues the game saved in
/// that slot, or starts a new one that is saved there; leaving the game (<see cref="Session.Leave"/>) and quitting
/// save it there too. <see cref="Loaded"/> tells a map instance's code that its world came from a save (do not spawn
/// the start-of-map things again).</para>
/// <para><b>Another version of the game:</b> components are matched by name and fields by name, as in scenes:
/// missing fields get their defaults, unknown ones are skipped, with warnings in the log
/// (<see cref="SaveGameInfo.SameVersion"/>).</para>
/// <para><b>SaveGames or the database (package me.database):</b> slots are snapshots of one game on the player's
/// computer, made and loaded when the player wants. The database is for data that lives on the server across games
/// and players: accounts, progress of an online game, rankings.</para>
/// <para><see cref="List"/>, <see cref="Latest"/>, <see cref="Exists"/>, <see cref="Delete"/> and
/// <see cref="Thumbnail"/> work everywhere (a client's load menu); <see cref="SaveAsync"/> and
/// <see cref="LoadAsync"/> are for server code.</para>
/// </remarks>
/// <example>
/// <code>
/// // server: a [ServerRpc] from the pause menu
/// [Handler]
/// async void OnSave(Player from, SaveRequest msg)
/// {
///     bool ok = await SaveGames.SaveAsync(msg.Slot, new SaveOptions { Title = CurrentWorld.Instance.Map });
///     Net.Send(from, new SaveResult(ok));
/// }
///
/// // client: the load menu
/// foreach (var save in SaveGames.List()) Log.Info($"{save.Slot}: {save.Title} ({save.Date:g})");
/// Session.StartLocal(new LocalGame { Save = SaveGames.Latest });
/// </code>
/// </example>
public static class SaveGames
{
    /// <summary>The folder of the saved games (created by the first save).</summary>
    public static unsafe string Folder => Text((b, n) => Native.Api->SaveGamesFolder(b, n));

    /// <summary>Every saved game, newest first.</summary>
    /// <returns>The slots and their headers (no game data is read).</returns>
    /// <example>
    /// <code>
    /// var saves = SaveGames.List();
    /// if (saves.Length &gt; 0) Log.Info($"last played {saves[0].Date:g} in {saves[0].Map}");
    /// </code>
    /// </example>
    public static unsafe SaveGameInfo[] List()
    {
        if (JsonNode.Parse(Text((b, n) => Native.Api->SaveGamesList(b, n))) is not JsonArray list) return Array.Empty<SaveGameInfo>();
        var result = new List<SaveGameInfo>();
        foreach (var node in list)
        {
            if (node is not JsonObject o) continue;
            result.Add(new SaveGameInfo(
                EngineEnvironment.Text(o["slot"]) ?? "",
                EngineEnvironment.Text(o["title"]) ?? "",
                DateTime.TryParse(EngineEnvironment.Text(o["date"]), System.Globalization.CultureInfo.InvariantCulture,
                                  System.Globalization.DateTimeStyles.AdjustToUniversal | System.Globalization.DateTimeStyles.AssumeUniversal, out var date) ? date : default,
                EngineEnvironment.Text(o["map"]) ?? "",
                EngineEnvironment.Number(o["simulationTime"]) ?? 0,
                EngineEnvironment.Bool(o["thumbnail"]) == true,
                EngineEnvironment.Bool(o["sameVersion"]) != false));
        }
        return result.ToArray();
    }

    /// <summary>The newest saved game's slot, or null when there is none ("Continue" in a main menu).</summary>
    /// <example>
    /// <code>
    /// if (SaveGames.Latest is { } slot) Session.StartLocal(new LocalGame { Save = slot });
    /// </code>
    /// </example>
    public static string? Latest => List() is { Length: > 0 } list ? list[0].Slot : null;

    /// <summary>True when the slot has a saved game.</summary>
    /// <param name="slot">The slot's name.</param>
    public static bool Exists(string slot) => Header(slot) != null;

    /// <summary>Deletes the saved game of a slot (and its backup).</summary>
    /// <param name="slot">The slot's name.</param>
    /// <returns>False when there was none.</returns>
    /// <example>
    /// <code>
    /// SaveGames.Delete("slot1");   // "New game" over an old one
    /// Session.StartLocal(new LocalGame { Save = "slot1" });
    /// </code>
    /// </example>
    public static unsafe bool Delete(string slot)
    {
        using var text = new Utf8String(slot);
        return Native.Api->SaveGamesDelete(text.Ptr) != 0;
    }

    /// <summary>The picture saved with a slot (PNG bytes, <see cref="SaveOptions.Thumbnail"/>), or null.</summary>
    /// <param name="slot">The slot's name.</param>
    public static byte[]? Thumbnail(string slot)
    {
        string? data = EngineEnvironment.Text(Header(slot)?["thumbnail"]);
        if (string.IsNullOrEmpty(data)) return null;
        try { return Convert.FromBase64String(data); }
        catch (FormatException) { return null; }
    }

    /// <summary>
    /// Server: true in a map instance whose world came from a saved game (its entities are the saved ones, not
    /// the map's scenes). Skip what you create when a map starts (spawners, the first wave): it is in the save.
    /// </summary>
    /// <example>
    /// <code>
    /// public override void OnStart()
    /// {
    ///     if (!SaveGames.Loaded) SpawnStartingEnemies();
    /// }
    /// </code>
    /// </example>
    public static unsafe bool Loaded => WorldContext.Current is ServerContext server && Native.Api->ServerRestored((void*)server.NativeHost) != 0;

    /// <summary>
    /// Server: saves the whole game into a slot (replacing what was there). The state is taken between ticks
    /// (right away from handlers, after the tick from <c>OnTick</c>), the file is written on a worker thread.
    /// </summary>
    /// <param name="slot">The slot: letters, digits, <c>- _ .</c> and spaces, at most 64.</param>
    /// <param name="options">A title and a picture for the load menu.</param>
    /// <returns>True when the file was written; false (with an error in the log) otherwise.</returns>
    /// <exception cref="InvalidOperationException">Called on a client (ask the server with a message).</exception>
    /// <example>
    /// <code>
    /// if (await SaveGames.SaveAsync("autosave")) Log.Info("saved");
    /// </code>
    /// </example>
    public static async Task<bool> SaveAsync(string slot, SaveOptions? options = null)
    {
        var header = new JsonObject();
        if (!string.IsNullOrEmpty(options?.Title)) header["title"] = options.Title;
        if (options?.Thumbnail is { Length: > 0 } png) header["thumbnail"] = Convert.ToBase64String(png);
        nint process = Process(nameof(SaveAsync));
        ulong token = Request(process, slot, header.ToJsonString());
        return token != 0 && await Wait(process, token, $"SaveGames.SaveAsync({slot})");
    }

    /// <summary>
    /// Server: replaces the running game with the one saved in a slot. Every map instance closes (its systems stop:
    /// code after <c>await</c> in them does not continue), the saved ones start (<see cref="Loaded"/> is true there),
    /// the global world is replaced and every player goes to their saved place with their character.
    /// </summary>
    /// <param name="slot">The slot's name.</param>
    /// <returns>True when the game was loaded (seen from code that survives the load: global systems).</returns>
    /// <exception cref="InvalidOperationException">Called on a client (a local game: <c>Session.StartLocal(new LocalGame { Save = slot })</c>).</exception>
    /// <example>
    /// <code>
    /// // a GlobalSystem: [Handler] async void OnLoad(Player from, LoadRequest msg) => await SaveGames.LoadAsync(msg.Slot);
    /// </code>
    /// </example>
    public static async Task<bool> LoadAsync(string slot)
    {
        nint process = Process(nameof(LoadAsync));
        ulong token = RequestLoad(process, slot);
        return token != 0 && await Wait(process, token, $"SaveGames.LoadAsync({slot})");
    }

    private static unsafe ulong RequestLoad(nint process, string slot)
    {
        using var text = new Utf8String(slot);
        return Native.Api->ProcessLoadGame((void*)process, text.Ptr);
    }

    private static unsafe ulong Request(nint process, string slot, string header)
    {
        using var s = new Utf8String(slot);
        using var h = new Utf8String(header);
        return Native.Api->ProcessSaveGame((void*)process, s.Ptr, h.Ptr);
    }

    private static async Task<bool> Wait(nint process, ulong token, string what)
    {
        while (true)
        {
            int status = Status(process, token, out string error);
            if (status > 0) return true;
            if (status < 0)
            {
                Log.Warn($"{what}: {error}");
                return false;
            }
            await Task.Yield();  // the next tick of this world (or its idle frame while the server is paused)
        }
    }

    private static unsafe int Status(nint process, ulong token, out string error)
    {
        byte* buffer = stackalloc byte[512];
        buffer[0] = 0;
        int status = Native.Api->ProcessGameStatus((void*)process, token, buffer, 512);
        error = Marshal.PtrToStringUTF8((IntPtr)buffer) ?? "";
        return status;
    }

    private static unsafe nint Process(string what) => WorldContext.Current switch
    {
        ServerContext s => (nint)s.Process,
        GlobalContext g => (nint)g.Process,
        ClientContext => throw new InvalidOperationException($"SaveGames.{what} runs on the server: send it a message (a local game: Session.StartLocal with Save)"),
        _ => throw new InvalidOperationException("no world is running here: use this from systems (OnStart, OnTick, handlers)"),
    };

    private static unsafe JsonObject? Header(string slot)
    {
        using var text = new Utf8String(slot);
        uint length = Native.Api->SaveGamesHeader(text.Ptr, null, 0);
        if (length == 0) return null;
        var bytes = new byte[length];
        fixed (byte* p = bytes) Native.Api->SaveGamesHeader(text.Ptr, p, length);
        return JsonNode.Parse(Encoding.UTF8.GetString(bytes)) as JsonObject;
    }

    private unsafe delegate uint TextFn(byte* buffer, uint capacity);

    private static unsafe string Text(TextFn read)
    {
        uint length = read(null, 0);
        if (length == 0) return "";
        var bytes = new byte[length];
        fixed (byte* p = bytes) length = Math.Min(length, read(p, length));
        return Encoding.UTF8.GetString(bytes, 0, (int)length);
    }
}
