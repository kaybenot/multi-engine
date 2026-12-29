using System.Diagnostics;
using System.Text.Json.Nodes;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools.Mcp;

/// <summary>
/// The editors running on this computer and how to start one (docs/design/agent-mode.md). Every editor with its MCP
/// server on writes &lt;user data&gt;/MultiEngine/Editor/instances/&lt;pid&gt;.json (url, pid, project, background,
/// userDir, build: Debug or Release); the user's own editor also writes mcp.json next to it. An AI assistant's editor runs in the background
/// (editor.exe --background) with its own user folder, on any free port.
/// </summary>
internal static class EditorInstances
{
    public sealed record Instance(string Url, int Pid, string Project, string ProjectName, bool Background, string UserDir, DateTime Written,
                                  string Build = "");

    public static string EditorDataDir()
    {
        string baseDir;
        if (OperatingSystem.IsWindows()) baseDir = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
        else if (OperatingSystem.IsMacOS()) baseDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Library", "Application Support");
        else baseDir = Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } xdg ? xdg
             : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "share");
        return Path.Combine(baseDir, "MultiEngine", "Editor");
    }

    /// <summary>The user's editor (the default user folder's mcp.json).</summary>
    public static string DiscoveryFile() => Path.Combine(EditorDataDir(), "mcp.json");

    /// <summary>Every running editor, newest first. Files of editors that are gone are removed.</summary>
    public static List<Instance> List()
    {
        var list = new List<Instance>();
        string dir = Path.Combine(EditorDataDir(), "instances");
        if (!Directory.Exists(dir)) return list;
        foreach (string file in Directory.GetFiles(dir, "*.json"))
        {
            Instance? instance = Read(file);
            if (instance is null) continue;
            if (!ProcessRunning(instance.Pid))
            {
                try { File.Delete(file); } catch { }  // a crashed editor's file
                continue;
            }
            list.Add(instance);
        }
        list.Sort((a, b) => b.Written.CompareTo(a.Written));
        return list;
    }

    public static Instance? Read(string file)
    {
        try
        {
            // shared for writing and deleting: the editor replaces the file (rename) while we may be reading it
            string text;
            using (var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
            using (var reader = new StreamReader(stream))
                text = reader.ReadToEnd();
            var j = JsonNode.Parse(text);
            string? url = j?["url"]?.GetValue<string>();
            if (url is null) return null;
            return new Instance(url, j?["pid"]?.GetValue<int>() ?? 0, j?["project"]?.GetValue<string>() ?? "", j?["projectName"]?.GetValue<string>() ?? "",
                j?["background"]?.GetValue<bool>() ?? false, j?["userDir"]?.GetValue<string>() ?? "", File.GetLastWriteTimeUtc(file),
                j?["build"]?.GetValue<string>() ?? "");
        }
        catch { return null; }
    }

    /// <summary>The editor that has `project` open (null when none does).</summary>
    public static Instance? WithProject(string project)
    {
        string want = Normalize(project);
        return List().FirstOrDefault(i => i.Project.Length > 0 && string.Equals(Normalize(i.Project), want, PathComparison));
    }

    public static string Normalize(string folder)
    {
        try { folder = Path.GetFullPath(folder); } catch { }
        return folder.Replace('\\', '/').TrimEnd('/');
    }

    private static StringComparison PathComparison => OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;

    public static bool ProcessRunning(int pid)
    {
        if (pid <= 0) return false;
        try
        {
            using var p = Process.GetProcessById(pid);
            return !p.HasExited;
        }
        catch { return false; }
    }

    /// <summary>
    /// editor.exe of this engine: an installed engine has it in bin/, a source checkout in build/&lt;Config&gt;/bin.
    /// With both configurations built it is the Release one (a Debug editor is several times slower, and "the newest
    /// build" made it a matter of chance which one started); `config` ("Debug" / "Release", from `--config` or the
    /// ME_EDITOR_CONFIG variable) asks for one of them, and then only that one will do.
    /// </summary>
    public static string? FindEditor(string engineDir, string? config = null) => FindEditor(engineDir, config, out _);

    /// <summary>FindEditor, with a note when the other configuration was built more recently than the one chosen.</summary>
    public static string? FindEditor(string engineDir, string? config, out string? note)
    {
        note = null;
        string exe = OperatingSystem.IsWindows() ? "editor.exe" : "editor";
        string installed = Path.Combine(engineDir, "bin", exe);
        if (File.Exists(installed)) return installed;
        string? Built(string c) => new[] { Path.Combine(engineDir, "build", c, "bin", exe), Path.Combine(engineDir, "build", c, "bin", c, exe) }.FirstOrDefault(File.Exists);
        config ??= Environment.GetEnvironmentVariable("ME_EDITOR_CONFIG");
        if (!string.IsNullOrWhiteSpace(config))
            return Built(config.Trim().Equals("debug", StringComparison.OrdinalIgnoreCase) ? "Debug" : "Release");
        string? release = Built("Release"), debug = Built("Debug");
        if (release is not null && debug is not null && File.GetLastWriteTimeUtc(debug) > File.GetLastWriteTimeUtc(release))
            note = "The Debug build of the editor is newer than the Release one that was started: build Release (build.bat) to get the latest engine changes, or ask for the Debug editor (--config debug / ME_EDITOR_CONFIG=Debug).";
        return release ?? debug;
    }

    public sealed record StartResult(Instance? Instance, string? Error, int Pid, double Seconds, string? Note = null);

    /// <summary>
    /// Starts an editor with `project` and waits until its MCP server is up (its instance file names the project).
    /// background: --background (no window, no focus taken, no sound; its own user folder unless userDir is given).
    /// An editor that already has the project open is returned as it is.
    /// </summary>
    public static async Task<StartResult> StartAsync(string engineDir, string project, bool background, string? userDir, TimeSpan timeout,
                                                     CancellationToken cancel = default, string? config = null, string? quitAfter = null)
    {
        project = Path.GetFullPath(project);
        if (!Directory.Exists(project)) return new StartResult(null, $"The project folder does not exist: {project}", 0, 0);
        if (!Directory.EnumerateFiles(project, "*.meproject").Any())
            return new StartResult(null, $"{project} is not a Multi Engine project (no .meproject file in it).", 0, 0);
        if (WithProject(project) is { } running) return new StartResult(running, null, running.Pid, 0);
        string? exe = FindEditor(engineDir, config, out string? note);
        if (exe is null)
            return new StartResult(null, $"editor.exe was not found under {engineDir} (bin/ or build/<Config>/bin/{(string.IsNullOrWhiteSpace(config) ? "" : ", configuration " + config)}): build the engine first (build.bat).", 0, 0);

        var start = new ProcessStartInfo(exe)
        {
            UseShellExecute = false,
            CreateNoWindow = true,  // no console window either
            WorkingDirectory = Path.GetDirectoryName(exe)!,
            RedirectStandardOutput = true,  // its log: drained below (a full pipe would stall the editor)
            RedirectStandardError = true,
        };
        start.ArgumentList.Add("--project");
        start.ArgumentList.Add(project);
        if (background) start.ArgumentList.Add("--background");
        if (background && !string.IsNullOrEmpty(quitAfter))
        {
            start.ArgumentList.Add("--background-quit");
            start.ArgumentList.Add(quitAfter);
        }
        if (!string.IsNullOrEmpty(userDir))
        {
            start.ArgumentList.Add("--user-dir");
            start.ArgumentList.Add(Path.GetFullPath(userDir));
        }
        var watch = Stopwatch.StartNew();
        var lastLines = new Queue<string>();
        void Keep(string? line)
        {
            if (line is null) return;
            lock (lastLines)
            {
                lastLines.Enqueue(line);
                while (lastLines.Count > 20) lastLines.Dequeue();
            }
        }
        Process process;
        try
        {
            process = Process.Start(start) ?? throw new InvalidOperationException("Process.Start returned nothing");
        }
        catch (Exception e)
        {
            return new StartResult(null, $"{exe} could not be started: {e.Message}", 0, 0);
        }
        process.OutputDataReceived += (_, e) => Keep(e.Data);
        process.ErrorDataReceived += (_, e) => Keep(e.Data);
        process.BeginOutputReadLine();
        process.BeginErrorReadLine();

        while (watch.Elapsed < timeout && !cancel.IsCancellationRequested)
        {
            if (process.HasExited)
            {
                string tail;
                lock (lastLines) tail = string.Join("\n", lastLines.Where(l => l.Contains("error", StringComparison.OrdinalIgnoreCase) || l.StartsWith("[warn")));
                return new StartResult(null, $"The editor exited (code {process.ExitCode}) before it was ready.{(tail.Length > 0 ? "\n" + tail : "")}",
                                       process.Id, watch.Elapsed.TotalSeconds);
            }
            if (WithProject(project) is { } ready && ready.Pid == process.Id) return new StartResult(ready, null, process.Id, watch.Elapsed.TotalSeconds, note);
            await Task.Delay(300, cancel).ConfigureAwait(false);
        }
        string lines;
        lock (lastLines) lines = string.Join("\n", lastLines);
        return new StartResult(null, $"The editor (process {process.Id}) did not open the project within {timeout.TotalSeconds:0} s. Its last log lines:\n{lines}",
                               process.Id, watch.Elapsed.TotalSeconds);
    }

    /// <summary>`Engine.Tools editor start|list ...`</summary>
    public static async Task<int> CommandAsync(string[] args, Func<string, string?> option, string engineDir)
    {
        string verb = args.Length > 1 ? args[1] : "list";
        switch (verb)
        {
            case "list":
            {
                var all = new JsonArray();
                foreach (var i in List())
                    all.Add(new JsonObject { ["pid"] = i.Pid, ["url"] = i.Url, ["project"] = i.Project, ["background"] = i.Background, ["build"] = i.Build, ["userDir"] = i.UserDir });
                Console.WriteLine(all.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
                return 0;
            }
            case "start":
            {
                string? project = option("--project") ?? (args.Length > 2 && !args[2].StartsWith("--") ? args[2] : null);
                if (project is null)
                {
                    Console.Error.WriteLine("editor start: --project <folder> is missing");
                    return 2;
                }
                bool background = args.Contains("--background") || !args.Contains("--visible");
                var result = await StartAsync(engineDir, project, background, option("--user-dir"), TimeSpan.FromSeconds(double.TryParse(option("--timeout"), out double t) ? t : 180),
                                              config: option("--config"), quitAfter: option("--quit-after"));
                if (result.Instance is null)
                {
                    Console.Error.WriteLine(result.Error);
                    return 1;
                }
                var started = new JsonObject
                {
                    ["pid"] = result.Instance.Pid,
                    ["url"] = result.Instance.Url,
                    ["project"] = result.Instance.Project,
                    ["background"] = result.Instance.Background,
                    ["build"] = result.Instance.Build,
                    ["userDir"] = result.Instance.UserDir,
                    ["seconds"] = Math.Round(result.Seconds, 1),
                };
                if (result.Note is not null) started["note"] = result.Note;
                Console.WriteLine(started.ToJsonString());
                return 0;
            }
            case "show":
            case "quit":
            {
                // the user takes the editor back: its window on screen and in front (show), or it closes (quit)
                string? project = option("--project");
                var target = project is not null ? WithProject(project) : List().FirstOrDefault(i => i.Background);
                if (target is null)
                {
                    Console.Error.WriteLine(project is not null ? $"No running editor has {project} open." : "No editor runs in the background.");
                    return 1;
                }
                var (ok, text) = await CallToolAsync(target.Url, verb == "show" ? "editor_window" : "editor_quit",
                    verb == "show" ? new JsonObject { ["action"] = "show", ["activate"] = true } : new JsonObject { ["unsaved"] = args.Contains("--discard") ? "discard" : "save", ["userAsked"] = args.Contains("--user-asked") });
                Console.WriteLine(text);
                return ok ? 0 : 1;
            }
            default:
                Console.Error.WriteLine($"editor: unknown '{verb}' (start, list, show, quit)");
                return 2;
        }
    }

    /// <summary>One tool call on an editor's MCP endpoint (a session of its own).</summary>
    public static async Task<(bool ok, string text)> CallToolAsync(string url, string tool, JsonObject arguments)
    {
        using var http = new HttpClient(new SocketsHttpHandler { UseProxy = false }) { Timeout = TimeSpan.FromSeconds(60) };
        async Task<(HttpResponseMessage, string)> Post(JsonObject body, string? session)
        {
            var req = new HttpRequestMessage(HttpMethod.Post, url) { Content = new StringContent(body.ToJsonString(), System.Text.Encoding.UTF8, "application/json") };
            req.Headers.Accept.ParseAdd("application/json");
            req.Headers.Accept.ParseAdd("text/event-stream");
            if (session is not null) req.Headers.TryAddWithoutValidation("Mcp-Session-Id", session);
            var res = await http.SendAsync(req);
            return (res, await res.Content.ReadAsStringAsync());
        }
        try
        {
            var (init, _) = await Post(new JsonObject
            {
                ["jsonrpc"] = "2.0", ["id"] = 1, ["method"] = "initialize",
                ["params"] = new JsonObject { ["protocolVersion"] = "2025-06-18", ["capabilities"] = new JsonObject(), ["clientInfo"] = new JsonObject { ["name"] = "Engine.Tools", ["version"] = "1" } },
            }, null);
            string? session = init.Headers.TryGetValues("Mcp-Session-Id", out var ids) ? ids.FirstOrDefault() : null;
            await Post(new JsonObject { ["jsonrpc"] = "2.0", ["method"] = "notifications/initialized" }, session);
            var (_, text) = await Post(new JsonObject { ["jsonrpc"] = "2.0", ["id"] = 2, ["method"] = "tools/call", ["params"] = new JsonObject { ["name"] = tool, ["arguments"] = arguments } }, session);
            var answer = JsonNode.Parse(text);
            var result = answer?["result"];
            string content = string.Join("\n", (result?["content"] as JsonArray ?? new JsonArray()).Select(c => c?["text"]?.GetValue<string>() ?? ""));
            bool error = result?["isError"]?.GetValue<bool>() ?? answer?["error"] is not null;
            if (session is not null) await EndSessionAsync(http, url, session);
            return (!error, content.Length > 0 ? content : text);
        }
        catch (Exception e)
        {
            return (false, $"The editor at {url} did not answer: {e.Message}");
        }
    }

    /// <summary>Tells an editor that a client is done with it. Never fails: the editor may be gone, or closing.</summary>
    public static async Task EndSessionAsync(HttpClient http, string url, string session)
    {
        try
        {
            using var limit = new CancellationTokenSource(TimeSpan.FromSeconds(2));
            using var request = new HttpRequestMessage(HttpMethod.Delete, url);
            request.Headers.TryAddWithoutValidation("Mcp-Session-Id", session);
            using var answer = await http.SendAsync(request, limit.Token);
        }
        catch (Exception e) when (e is HttpRequestException or OperationCanceledException) { }
    }

    // keeps EngineLocator referenced for the default engine folder of the bridge
    public static string DefaultEngineDir() => EngineLocator.DefaultEngineDir();
}
