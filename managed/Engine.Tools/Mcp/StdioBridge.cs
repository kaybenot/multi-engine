using System.Net;
using System.Net.Http.Headers;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MultiEngine.Tools.Mcp;

/// <summary>
/// `Engine.Tools mcp`: an MCP server on stdin / stdout for clients that start their servers as
/// programs (Claude Desktop, Claude Code, ...). It forwards every message to a running editor's MCP
/// endpoint (Streamable HTTP on localhost) and its notifications back. Which editor: --url; else the one
/// that has --project open (any running editor, also an assistant's in the background: EditorInstances);
/// else the user's editor (&lt;user data&gt;/MultiEngine/Editor/mcp.json), else the newest running one.
/// When none runs it still answers, so the client stays connected, and offers the tool editor_start,
/// which starts an editor (in the background by default: no window, no focus taken, no sound) and
/// connects to it; then "tools changed". editor_start is offered next to the editor's own tools too
/// (another project, a second editor).
/// </summary>
internal sealed class StdioBridge
{
    private readonly string? _fixedUrl;
    private readonly string _engineDir;
    private string? _project;  // --project, or the one editor_start opened: the editor that has it open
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

    public StdioBridge(Stream output, string? url, string? project = null, string? engineDir = null)
    {
        _out = output;
        _fixedUrl = url;
        _project = string.IsNullOrWhiteSpace(project) ? null : Path.GetFullPath(project);
        _engineDir = engineDir ?? EditorInstances.DefaultEngineDir();
    }

    public static string DiscoveryFile() => EditorInstances.DiscoveryFile();

    private string? EditorUrl()
    {
        if (_fixedUrl is not null) return _fixedUrl;
        string? project;
        lock (_lock) project = _project;
        if (project is not null) return EditorInstances.WithProject(project)?.Url;  // that project's editor, or none
        // the user's editor, else the newest running one (e.g. an assistant's in the background)
        if (EditorInstances.Read(DiscoveryFile()) is { } user && EditorInstances.ProcessRunning(user.Pid)) return user.Url;
        return EditorInstances.List().FirstOrDefault()?.Url;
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
        await SayGoodbyeAsync();
        return 0;
    }

    // The client is done: the editor hears it at once (one in the background closes itself when nobody is left).
    private async Task SayGoodbyeAsync()
    {
        string? session;
        lock (_lock) session = _session;
        if (session is null || EditorUrl() is not { } url) return;
        await EditorInstances.EndSessionAsync(_http, url, session);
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

        // editor_start is the bridge's own tool, with or without an editor
        if (method == "tools/call" && message?["params"]?["name"]?.GetValue<string>() == "editor_start")
        {
            JsonNode started = await StartEditorAsync(message?["params"]?["arguments"]);
            await WriteAsync(new JsonObject { ["jsonrpc"] = "2.0", ["id"] = id, ["result"] = started }.ToJsonString());
            return;
        }

        var answer = await ForwardAsync(line, method == "initialize");
        if (answer is not null)
        {
            if (method == "tools/list" && answer.Length > 0) answer = WithEditorStart(answer);
            if (answer.Length > 0) await WriteAsync(answer);
            return;
        }
        // no editor: answer here so the client stays connected
        if (id is null) return;
        string? project;
        lock (_lock) project = _project;
        JsonNode result = method switch
        {
            "initialize" => new JsonObject
            {
                ["protocolVersion"] = _initializeParams?["protocolVersion"]?.GetValue<string>() ?? "2025-06-18",
                ["capabilities"] = new JsonObject { ["tools"] = new JsonObject { ["listChanged"] = true }, ["prompts"] = new JsonObject { ["listChanged"] = false } },
                ["serverInfo"] = new JsonObject { ["name"] = "multi-engine", ["title"] = "Multi Engine editor (not running)", ["version"] = "bridge" },
                ["instructions"] = "The Multi Engine editor is not running" + (project is null ? "" : " with the project " + project) + ". "
                                   + "Start it with the tool editor_start (the project folder; in the background by default, so the user is "
                                   + "not disturbed); its tools appear then. The user can also start it (editor.exe or build.bat editor).",
            },
            "tools/list" => new JsonObject { ["tools"] = new JsonArray(EditorStartTool()) },
            "resources/list" => new JsonObject { ["resources"] = new JsonArray() },
            "prompts/list" => new JsonObject { ["prompts"] = new JsonArray() },
            "ping" => new JsonObject(),
            "tools/call" => ToolError("The Multi Engine editor is not running: start it with editor_start (the project folder)."
                                      + " An editor in the background closes itself after a while without use; its unsaved changes are kept and are back when it starts again."),
            _ => null!,
        };
        if (result is null) await WriteAsync(Error(id, -32601, "The Multi Engine editor is not running"));
        else await WriteAsync(new JsonObject { ["jsonrpc"] = "2.0", ["id"] = id, ["result"] = result }.ToJsonString());
    }

    // ---- editor_start: offered by the bridge itself, with or without an editor

    private static JsonObject EditorStartTool() => new()
    {
        ["name"] = "editor_start",
        ["title"] = "Start the editor",
        ["description"] =
            "Starts a Multi Engine editor with a game project and connects this MCP session to it (its tools appear, the "
            + "tool list changes). background = true (default): the editor runs without a window, never takes the focus, "
            + "plays no sound and uses a lower priority and frame rate, so the user can keep working or playing; every "
            + "tool works there (screenshots, play mode, editor_state / editor_ui_tree / editor_ui_action for the UI). It "
            + "keeps its own settings and window layout, the user's are untouched. An editor that already has the project "
            + "open (the user's, or one started before) is used as it is: one editor per project. Takes 10-60 s (C# is "
            + "loaded, scripts may build). Close it with editor_quit when you are done (not the user's own editor: alreadyRunning = true "
            + "and background = false). Without tool calls for a while (10 min unless the user changed it) an editor in the "
            + "background closes itself; its unsaved changes are kept and are back at the next editor_start.",
        ["inputSchema"] = new JsonObject
        {
            ["type"] = "object",
            ["properties"] = new JsonObject
            {
                ["project"] = new JsonObject { ["type"] = "string", ["description"] = "The game project's folder (the one with the .meproject file), absolute path" },
                ["background"] = new JsonObject { ["type"] = "boolean", ["description"] = "Without a window (default true); false: a normal editor window on the user's screen" },
                ["userDir"] = new JsonObject { ["type"] = "string", ["description"] = "The editor's settings folder (default: its own one per project, next to the user's editor data)" },
                ["config"] = new JsonObject { ["type"] = "string", ["description"] = "Which build of the editor: 'Release' (default when it is built) or 'Debug' (several times slower: only to debug the engine)" },
            },
            ["required"] = new JsonArray("project"),
        },
    };

    private async Task<JsonNode> StartEditorAsync(JsonNode? arguments)
    {
        string? project = arguments?["project"]?.GetValue<string>();
        if (string.IsNullOrWhiteSpace(project)) return ToolError("Give 'project': the game project's folder.");
        bool background = arguments?["background"]?.GetValue<bool>() ?? true;
        string? userDir = arguments?["userDir"]?.GetValue<string>();
        var result = await EditorInstances.StartAsync(_engineDir, project, background, userDir, TimeSpan.FromSeconds(240), config: arguments?["config"]?.GetValue<string>());
        if (result.Instance is null) return ToolError(result.Error ?? "The editor did not start.");
        lock (_lock)
        {
            _project = result.Instance.Project;  // from now on this session talks to it
            _session = null;
        }
        _toldNoEditor = false;
        if (_initializeParams is not null) await NotifyToolsChanged();
        var info = new JsonObject
        {
            ["pid"] = result.Instance.Pid,
            ["url"] = result.Instance.Url,
            ["project"] = result.Instance.Project,
            ["background"] = result.Instance.Background,
            ["build"] = result.Instance.Build,
            ["userDir"] = result.Instance.UserDir,
            ["alreadyRunning"] = result.Seconds == 0,
            ["seconds"] = Math.Round(result.Seconds, 1),
            ["next"] = "List the tools again: the editor's tools are there now. Start with project_info and editor_state.",
        };
        return new JsonObject
        {
            ["content"] = new JsonArray(new JsonObject { ["type"] = "text", ["text"] = info.ToJsonString() }),
            ["structuredContent"] = info,
        };
    }

    private static JsonObject ToolError(string text) =>
        new() { ["content"] = new JsonArray(new JsonObject { ["type"] = "text", ["text"] = text }), ["isError"] = true };

    // the editor's tools/list answer + editor_start
    private static string WithEditorStart(string answer)
    {
        try
        {
            var j = JsonNode.Parse(answer);
            if (j?["result"]?["tools"] is JsonArray tools && !tools.Any(t => t?["name"]?.GetValue<string>() == "editor_start"))
            {
                tools.Add(EditorStartTool());
                return j.ToJsonString();
            }
        }
        catch (JsonException) { }
        return answer;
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
