using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MultiEngine.Tools.Mcp;

/// <summary>
/// `Engine.Tools mcp`: an MCP server on stdin / stdout for clients that start their servers as
/// programs (Claude Desktop, ...). It forwards every message to the running editor's MCP endpoint
/// (Streamable HTTP on localhost, written by the editor to &lt;user data&gt;/MultiEngine/Editor/mcp.json)
/// and its notifications back. When the editor is not running it still answers, so the client
/// stays connected: no tools until the editor starts, then "tools changed".
/// </summary>
internal sealed class StdioBridge
{
    private readonly string? _fixedUrl;
    private readonly HttpClient _http = new(new SocketsHttpHandler { UseProxy = false, PooledConnectionIdleTimeout = TimeSpan.FromSeconds(30) })
    {
        Timeout = Timeout.InfiniteTimeSpan,  // tool calls (builds) may take minutes; the editor has its own timeouts
    };
    private readonly SemaphoreSlim _stdout = new(1, 1);
    private readonly Stream _out;
    private readonly object _lock = new();
    private string? _session;
    private JsonNode? _initializeParams;  // to connect again after the editor restarted
    private CancellationTokenSource? _stream;
    private bool _toldNoEditor;

    public StdioBridge(Stream output, string? url)
    {
        _out = output;
        _fixedUrl = url;
    }

    public static string DiscoveryFile()
    {
        string baseDir;
        if (OperatingSystem.IsWindows()) baseDir = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
        else if (OperatingSystem.IsMacOS()) baseDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Library", "Application Support");
        else baseDir = Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } xdg ? xdg
             : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "share");
        return Path.Combine(baseDir, "MultiEngine", "Editor", "mcp.json");
    }

    private string? EditorUrl()
    {
        if (_fixedUrl is not null) return _fixedUrl;
        try
        {
            var j = JsonNode.Parse(File.ReadAllText(DiscoveryFile()));
            return j?["url"]?.GetValue<string>();
        }
        catch { return null; }
    }

    public async Task<int> RunAsync(Stream input)
    {
        var reader = new StreamReader(input, new UTF8Encoding(false));
        var pending = new List<Task>();
        _ = Task.Run(WatchEditorAsync);
        while (await reader.ReadLineAsync() is { } line)
        {
            if (string.IsNullOrWhiteSpace(line)) continue;
            pending.Add(Task.Run(() => HandleAsync(line)));
            pending.RemoveAll(t => t.IsCompleted);
        }
        await Task.WhenAll(pending);
        _stream?.Cancel();
        return 0;
    }

    private async Task HandleAsync(string line)
    {
        JsonNode? message;
        try { message = JsonNode.Parse(line); }
        catch (JsonException)
        {
            await WriteAsync(Error(null, -32700, "Parse error"));
            return;
        }
        var id = message?["id"]?.DeepClone();
        string method = message?["method"]?.GetValue<string>() ?? "";
        if (method == "initialize") _initializeParams = message?["params"]?.DeepClone();

        var answer = await ForwardAsync(line, method == "initialize");
        if (answer is not null)
        {
            if (answer.Length > 0) await WriteAsync(answer);
            return;
        }
        // the editor is not running: answer here so the client stays connected
        if (id is null) return;
        JsonNode result = method switch
        {
            "initialize" => new JsonObject
            {
                ["protocolVersion"] = _initializeParams?["protocolVersion"]?.GetValue<string>() ?? "2025-06-18",
                ["capabilities"] = new JsonObject { ["tools"] = new JsonObject { ["listChanged"] = true }, ["prompts"] = new JsonObject { ["listChanged"] = false } },
                ["serverInfo"] = new JsonObject { ["name"] = "multi-engine", ["title"] = "Multi Engine editor (not running)", ["version"] = "bridge" },
                ["instructions"] = "The Multi Engine editor is not running. Its tools appear when the user starts it (editor.exe or build.bat editor).",
            },
            "tools/list" => new JsonObject { ["tools"] = new JsonArray() },
            "resources/list" => new JsonObject { ["resources"] = new JsonArray() },
            "prompts/list" => new JsonObject { ["prompts"] = new JsonArray() },
            "ping" => new JsonObject(),
            "tools/call" => new JsonObject
            {
                ["content"] = new JsonArray(new JsonObject { ["type"] = "text", ["text"] = "The Multi Engine editor is not running: ask the user to start it." }),
                ["isError"] = true,
            },
            _ => null!,
        };
        if (result is null) await WriteAsync(Error(id, -32601, "The Multi Engine editor is not running"));
        else await WriteAsync(new JsonObject { ["jsonrpc"] = "2.0", ["id"] = id, ["result"] = result }.ToJsonString());
    }

    /// <summary>Sends one message to the editor. Null: the editor cannot be reached. "": nothing to answer.</summary>
    private async Task<string?> ForwardAsync(string body, bool isInitialize)
    {
        for (int attempt = 0; attempt < 2; attempt++)
        {
            string? url = EditorUrl();
            if (url is null) return null;
            if (!isInitialize && _session is null && _initializeParams is not null && !await ReconnectAsync(url)) return null;
            try
            {
                using var request = new HttpRequestMessage(HttpMethod.Post, url) { Content = new StringContent(body, Encoding.UTF8, "application/json") };
                request.Headers.Accept.ParseAdd("application/json");
                request.Headers.Accept.ParseAdd("text/event-stream");
                if (_session is not null && !isInitialize) request.Headers.TryAddWithoutValidation("Mcp-Session-Id", _session);
                using var response = await _http.SendAsync(request, HttpCompletionOption.ResponseHeadersRead);
                if (response.Headers.TryGetValues("Mcp-Session-Id", out var ids))
                {
                    lock (_lock) _session = ids.FirstOrDefault();
                    StartNotifications(url);
                }
                if (response.StatusCode == HttpStatusCode.NotFound && !isInitialize)
                {
                    _session = null;  // the editor restarted: a new session, then again
                    continue;
                }
                if (response.StatusCode == HttpStatusCode.Accepted) return "";
                string text = await response.Content.ReadAsStringAsync();
                if (response.Content.Headers.ContentType?.MediaType == "text/event-stream")
                    return string.Join("\n", SseData(text));
                if (_toldNoEditor)
                {
                    _toldNoEditor = false;
                    await NotifyToolsChanged();
                }
                return text.Replace("\r", "").Replace("\n", "");
            }
            catch (HttpRequestException)
            {
                _session = null;  // editor gone (closed, restarting)
                if (attempt == 0 && _fixedUrl is null) continue;  // perhaps a new port in mcp.json
                return null;
            }
        }
        return null;
    }

    private async Task<bool> ReconnectAsync(string url)
    {
        var init = new JsonObject { ["jsonrpc"] = "2.0", ["id"] = "bridge-init", ["method"] = "initialize", ["params"] = _initializeParams!.DeepClone() };
        try
        {
            using var response = await _http.PostAsync(url, new StringContent(init.ToJsonString(), Encoding.UTF8, "application/json"));
            if (!response.IsSuccessStatusCode) return false;
            if (response.Headers.TryGetValues("Mcp-Session-Id", out var ids)) lock (_lock) _session = ids.FirstOrDefault();
            await _http.PostAsync(url, new StringContent("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}", Encoding.UTF8, "application/json"));
            StartNotifications(url);
            return true;
        }
        catch (HttpRequestException) { return false; }
    }

    // Notifications from the editor (tools changed) through its event stream.
    private void StartNotifications(string url)
    {
        lock (_lock)
        {
            _stream?.Cancel();
            _stream = new CancellationTokenSource();
        }
        var token = _stream.Token;
        string? session = _session;
        _ = Task.Run(async () =>
        {
            try
            {
                using var request = new HttpRequestMessage(HttpMethod.Get, url);
                request.Headers.Accept.Add(new MediaTypeWithQualityHeaderValue("text/event-stream"));
                if (session is not null) request.Headers.TryAddWithoutValidation("Mcp-Session-Id", session);
                using var response = await _http.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, token);
                if (!response.IsSuccessStatusCode) return;
                using var reader = new StreamReader(await response.Content.ReadAsStreamAsync(token));
                var data = new StringBuilder();
                while (!token.IsCancellationRequested && await reader.ReadLineAsync(token) is { } line)
                {
                    if (line.StartsWith("data:")) data.Append(line.AsSpan(5).TrimStart());
                    else if (line.Length == 0 && data.Length > 0)
                    {
                        await WriteAsync(data.ToString());
                        data.Clear();
                    }
                }
            }
            catch { }  // the editor closed: the watcher notices it
        }, token);
    }

    // While the editor is away, look for it every two seconds and tell the client when it is back.
    private async Task WatchEditorAsync()
    {
        bool wasThere = EditorReachable();
        while (true)
        {
            await Task.Delay(2000);
            bool there = EditorReachable();
            if (there == wasThere) continue;
            wasThere = there;
            _session = null;
            if (!there) _toldNoEditor = true;
            if (_initializeParams is not null) await NotifyToolsChanged();
        }
    }

    private bool EditorReachable()
    {
        string? url = EditorUrl();
        if (url is null || !Uri.TryCreate(url, UriKind.Absolute, out var uri)) return false;
        try
        {
            using var client = new System.Net.Sockets.TcpClient();
            return client.ConnectAsync(uri.Host, uri.Port).Wait(500) && client.Connected;
        }
        catch { return false; }
    }

    private Task NotifyToolsChanged() => WriteAsync("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/tools/list_changed\"}");

    private static IEnumerable<string> SseData(string text)
    {
        foreach (var block in text.Replace("\r", "").Split("\n\n"))
        {
            var data = string.Concat(block.Split('\n').Where(l => l.StartsWith("data:")).Select(l => l[5..].TrimStart()));
            if (data.Length > 0) yield return data;
        }
    }

    private static string Error(JsonNode? id, int code, string message) =>
        new JsonObject { ["jsonrpc"] = "2.0", ["id"] = id, ["error"] = new JsonObject { ["code"] = code, ["message"] = message } }.ToJsonString();

    private async Task WriteAsync(string json)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(json + "\n");
        await _stdout.WaitAsync();
        try
        {
            await _out.WriteAsync(bytes);
            await _out.FlushAsync();
        }
        finally { _stdout.Release(); }
    }
}
