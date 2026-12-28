using System.Buffers.Binary;
using System.IO.Pipes;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MultiEngine.Discord;

/// <summary>
/// The connection to the Discord app on this computer (its documented RPC over a local pipe): frames of an opcode, a length
/// and JSON. Everything runs on a background task; the newest status wins, and a Discord that is not running (yet) is looked
/// for again from time to time.
/// </summary>
internal sealed class DiscordConnection : IDisposable
{
    internal enum Opcode { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 }

    private const int MaxFrame = 1 << 20;     // of what Discord sends: far more than any answer
    private const int InvalidClientId = 4000;

    private readonly string _applicationId;
    private readonly Func<CancellationToken, Task<Stream?>> _open;
    private readonly TimeSpan _between, _retry;
    private readonly CancellationTokenSource _stop = new();
    private readonly SemaphoreSlim _wake = new(0, 1);
    private readonly Lock _lock = new();
    private readonly Queue<JsonObject> _commands = new();
    private JsonObject? _activity;
    private bool _activityChanged;
    private int _nonce;
    private string? _saidError;

    /// <summary>The player pressed Join, or accepted an invitation: the secret the host put in their status.</summary>
    public event Action<string>? Joined;
    /// <summary>Someone asks to join: their id and name.</summary>
    public event Action<string, string>? Asked;

    public DiscordUser? User { get; private set; }
    public bool Connected { get; private set; }
    public Task Running { get; private set; } = Task.CompletedTask;

    /// <param name="applicationId">The application's id on discord.com/developers.</param>
    /// <param name="open">Opens Discord's pipe, null when Discord does not run (tests: a stand-in).</param>
    /// <param name="between">The shortest time between two changes of the status (Discord takes 5 in 20 s).</param>
    /// <param name="retry">How long to wait before looking for Discord again.</param>
    public DiscordConnection(string applicationId, Func<CancellationToken, Task<Stream?>>? open = null, TimeSpan? between = null, TimeSpan? retry = null)
    {
        _applicationId = applicationId;
        _open = open ?? OpenPipeAsync;
        _between = between ?? TimeSpan.FromSeconds(4);
        _retry = retry ?? TimeSpan.FromSeconds(15);
    }

    /// <summary>Starts talking; subscribe to the events before.</summary>
    public void Start() => Running = Task.Run(RunAsync);

    /// <summary>What Discord shows from now on; null: nothing.</summary>
    public void SetActivity(JsonObject? activity)
    {
        lock (_lock)
        {
            _activity = activity;
            _activityChanged = true;
        }
        Wake();
    }

    /// <summary>The answer to someone who asked to join.</summary>
    public void Answer(string userId, bool accept)
    {
        lock (_lock)
            _commands.Enqueue(new JsonObject
            {
                ["cmd"] = accept ? "SEND_ACTIVITY_JOIN_INVITE" : "CLOSE_ACTIVITY_JOIN_REQUEST",
                ["args"] = new JsonObject { ["user_id"] = userId },
            });
        Wake();
    }

    public void Dispose()
    {
        _stop.Cancel();  // the pipe closes: Discord takes the status away
        Wake();
    }

    private void Wake()
    {
        try { _wake.Release(); }
        catch (SemaphoreFullException) { }  // awake already
    }

    private async Task RunAsync()
    {
        var cancel = _stop.Token;
        bool said = false;
        while (!cancel.IsCancellationRequested)
        {
            bool refused = false;
            try
            {
                await using var stream = await _open(cancel);
                if (stream is null)
                {
                    if (!said) Log.Info("discord: Discord is not running: no status (it is looked for again from time to time)");
                    said = true;
                }
                else
                {
                    refused = !await TalkAsync(stream, cancel);
                    said = false;
                }
            }
            catch (OperationCanceledException) when (cancel.IsCancellationRequested) { break; }
            catch (Exception ex) when (ex is IOException or SocketException or ObjectDisposedException or UnauthorizedAccessException or JsonException or OperationCanceledException or InvalidOperationException)
            {
                if (!said) Log.Info($"discord: the connection ended ({ex.Message})");
                said = true;
            }
            Connected = false;
            User = null;
            if (refused) return;  // the application id is wrong: asking again would not help
            try { await Task.Delay(_retry, cancel); }
            catch (OperationCanceledException) { break; }
        }
        Connected = false;
    }

    /// <summary>One connection from the handshake to its end. False: Discord does not know the application.</summary>
    private async Task<bool> TalkAsync(Stream stream, CancellationToken stop)
    {
        using var over = CancellationTokenSource.CreateLinkedTokenSource(stop);
        var writing = new SemaphoreSlim(1, 1);
        await WriteAsync(stream, writing, Opcode.Handshake, new JsonObject { ["v"] = 1, ["client_id"] = _applicationId }, stop);
        Task? sender = null;
        try
        {
            while (true)
            {
                var (opcode, json) = await ReadAsync(stream, stop);
                switch (opcode)
                {
                    case Opcode.Ping:
                        await WriteAsync(stream, writing, Opcode.Pong, json, stop);
                        break;
                    case Opcode.Close:
                        int code = Int(json?["code"]);
                        Log.Info($"discord: Discord closed the connection: {Text(json?["message"]) ?? "no reason"} ({code})");
                        if (code != InvalidClientId) return true;
                        Log.Warn($"discord: {_applicationId} is not an application of Discord (Project Settings > Discord > Application id)");
                        return false;
                    case Opcode.Frame when json is not null:
                        if (Text(json["evt"]) == "READY")
                        {
                            User = ReadUser(json["data"]?["user"]);
                            Connected = true;
                            Log.Info($"discord: connected{(User is { } user ? $" ({user.Name})" : "")}");
                            lock (_lock) _activityChanged = _activity is not null;  // Discord forgot it with the last connection
                            // Early: a player who pressed Join before the game ran is told as soon as someone listens.
                            foreach (string name in new[] { "ACTIVITY_JOIN", "ACTIVITY_JOIN_REQUEST" })
                                await WriteAsync(stream, writing, Opcode.Frame,
                                                 Command(new JsonObject { ["cmd"] = "SUBSCRIBE", ["evt"] = name, ["args"] = new JsonObject() }), stop);
                            sender ??= SendAsync(stream, writing, over.Token);
                        }
                        else Handle(json);
                        break;
                }
            }
        }
        finally
        {
            over.Cancel();
            if (sender is not null) await sender;
        }
    }

    private async Task SendAsync(Stream stream, SemaphoreSlim writing, CancellationToken cancel)
    {
        long? last = null;
        try
        {
            while (true)
            {
                JsonObject? command = null;
                TimeSpan wait = Timeout.InfiniteTimeSpan;
                lock (_lock)
                {
                    if (_commands.Count > 0) command = _commands.Dequeue();
                    else if (_activityChanged)
                    {
                        wait = last is { } sent ? _between - TimeSpan.FromMilliseconds(Environment.TickCount64 - sent) : TimeSpan.Zero;
                        if (wait <= TimeSpan.Zero)
                        {
                            _activityChanged = false;
                            last = Environment.TickCount64;
                            command = new JsonObject
                            {
                                ["cmd"] = "SET_ACTIVITY",
                                ["args"] = new JsonObject { ["pid"] = Environment.ProcessId, ["activity"] = _activity?.DeepClone() },
                            };
                        }
                    }
                }
                if (command is not null) await WriteAsync(stream, writing, Opcode.Frame, Command(command), cancel);
                else await _wake.WaitAsync(wait, cancel);
            }
        }
        catch (Exception ex) when (ex is OperationCanceledException or IOException or SocketException or ObjectDisposedException) { }  // the reader sees the end too
    }

    private JsonObject Command(JsonObject command)
    {
        command["nonce"] = Interlocked.Increment(ref _nonce).ToString();
        return command;
    }

    private void Handle(JsonObject json)
    {
        var data = json["data"];
        switch (Text(json["evt"]))
        {
            case "ACTIVITY_JOIN" when Text(data?["secret"]) is { } secret:
                Joined?.Invoke(secret);
                break;
            case "ACTIVITY_JOIN_REQUEST" when ReadUser(data?["user"]) is { } user:
                Asked?.Invoke(user.Id, user.Name);
                break;
            case "ERROR":
                string error = $"{Text(json["cmd"])}: {Text(data?["message"])} ({Int(data?["code"])})";
                if (error != _saidError) Log.Warn($"discord: {error}");
                _saidError = error;
                break;
        }
    }

    private static DiscordUser? ReadUser(JsonNode? node)
    {
        if (Text(node?["id"]) is not { Length: > 0 } id) return null;
        string name = Text(node!["global_name"]) is { Length: > 0 } shown ? shown : Text(node["username"]) ?? id;
        string? avatar = Text(node["avatar"]);
        return new DiscordUser(id, name, string.IsNullOrEmpty(avatar) ? null : $"https://cdn.discordapp.com/avatars/{id}/{avatar}.png");
    }

    private static string? Text(JsonNode? node) => node is JsonValue v && v.TryGetValue(out string? text) ? text : null;
    private static int Int(JsonNode? node) => node is JsonValue v && v.TryGetValue(out int number) ? number : 0;

    // ---- frames

    internal static byte[] Encode(Opcode opcode, JsonObject? json)
    {
        byte[] body = Encoding.UTF8.GetBytes(json?.ToJsonString() ?? "{}");
        byte[] frame = new byte[8 + body.Length];
        BinaryPrimitives.WriteInt32LittleEndian(frame, (int)opcode);
        BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4), body.Length);
        body.CopyTo(frame, 8);
        return frame;
    }

    /// <summary>A frame in one write: Discord reads a message of the pipe at a time.</summary>
    internal static async Task WriteAsync(Stream stream, SemaphoreSlim writing, Opcode opcode, JsonObject? json, CancellationToken cancel)
    {
        byte[] frame = Encode(opcode, json);
        await writing.WaitAsync(cancel);
        try
        {
            await stream.WriteAsync(frame, cancel);
            await stream.FlushAsync(cancel);
        }
        finally { writing.Release(); }
    }

    internal static async Task<(Opcode, JsonObject?)> ReadAsync(Stream stream, CancellationToken cancel)
    {
        byte[] header = new byte[8];
        await stream.ReadExactlyAsync(header, cancel);
        int length = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(4));
        if (length is < 0 or > MaxFrame) throw new IOException($"a frame of {length} bytes");
        byte[] body = new byte[length];
        await stream.ReadExactlyAsync(body, cancel);
        return ((Opcode)BinaryPrimitives.ReadInt32LittleEndian(header), length == 0 ? null : JsonNode.Parse(body) as JsonObject);
    }

    // ---- the pipe

    /// <summary>Where Discord's pipe can be on Linux and macOS: the first folder that is set, also inside Flatpak's and Snap's.</summary>
    internal static IEnumerable<string> SocketPaths(Func<string, string?> environment)
    {
        string folder = new[] { "XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP" }.Select(environment).FirstOrDefault(f => !string.IsNullOrEmpty(f)) ?? "/tmp";
        foreach (string inside in new[] { "", "app/com.discordapp.Discord", "snap.discord" })
            for (int i = 0; i < 10; i++) yield return Path.Combine(folder, inside, $"discord-ipc-{i}");
    }

    private static async Task<Stream?> OpenPipeAsync(CancellationToken cancel)
    {
        if (OperatingSystem.IsWindows())
        {
            for (int i = 0; i < 10; i++)
            {
                var pipe = new NamedPipeClientStream(".", $"discord-ipc-{i}", PipeDirection.InOut, PipeOptions.Asynchronous);
                try
                {
                    pipe.Connect(0);
                    return pipe;
                }
                catch (Exception ex) when (ex is TimeoutException or IOException or UnauthorizedAccessException) { await pipe.DisposeAsync(); }
            }
            return null;
        }
        foreach (string path in SocketPaths(Environment.GetEnvironmentVariable))
        {
            if (!File.Exists(path)) continue;
            var socket = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
            try
            {
                await socket.ConnectAsync(new UnixDomainSocketEndPoint(path), cancel);
                return new NetworkStream(socket, ownsSocket: true);
            }
            catch (Exception ex) when (ex is SocketException or ArgumentException) { socket.Dispose(); }  // left behind by a Discord that ended
        }
        return null;
    }
}
