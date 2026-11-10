using System.Collections.Concurrent;
using System.Text.Json.Nodes;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Text;
using MultiEngine.Tools.Features;
using MultiEngine.Tools.Workspace;

namespace MultiEngine.Tools.Lsp;

/// <summary>
/// The C# language server (LSP 3.17 subset). One instance serves one game project.
///
/// Threading: messages are read on one thread. Notifications that change documents are applied
/// right there, in order, so a request always sees every edit sent before it; requests then run
/// on the thread pool against a snapshot of the solution and can be cancelled ($/cancelRequest).
///
/// Engine extensions (all optional for a generic client):
///   multiEngine/status          server -> client: loading / ready / error, with a message
///   multiEngine/docUrl          documentation URL of the symbol (or keyword) at a position
///   multiEngine/completionEdit  the full edit of a completion item at the current caret
///                               (overrides, usings, ...; computed on the current text)
///   multiEngine/check           diagnostics of every script (or of "paths") without building
///   multiEngine/outline         types and members of a file with line ranges, as text
///   multiEngine/find            declarations (and with "references", uses) of a type / member
///   (the last three answer the editor's AI tools csharp_check, csharp_outline, csharp_find)
/// </summary>
internal sealed class LanguageServer
{
    private readonly JsonRpcConnection _rpc;
    private readonly Positions _positions = new();
    private readonly ConcurrentDictionary<string, CancellationTokenSource> _pending = new();
    private readonly CancellationTokenSource _shutdown = new();
    private string _engineDir;
    private string _language = "en";
    private GameWorkspace? _workspace;
    private Task _loadTask = Task.CompletedTask;
    private DiagnosticsPublisher? _diagnostics;
    private FeatureContext? _features;
    private bool _initialized;
    private bool _shutdownRequested;
    private int _reloadScheduled;

    public LanguageServer(Stream input, Stream output, string engineDir)
    {
        _rpc = new JsonRpcConnection(input, output);
        _engineDir = engineDir;
    }

    public async Task<int> RunAsync()
    {
        while (true)
        {
            JsonObject? message;
            try { message = _rpc.Read(); }
            catch (IOException) { message = null; }
            if (message == null) break;  // client went away

            string? method = (string?)message["method"];
            JsonNode? id = message["id"];
            JsonNode? @params = message["params"];
            if (method == null) continue;  // a response to a request of ours (none are waited for)

            if (id == null)
            {
                if (method == "exit") break;
                try { HandleNotification(method, @params); }
                catch (Exception ex) { Log($"{method}: {ex.Message}"); }
                continue;
            }
            StartRequest(id, method, @params);
        }
        _shutdown.Cancel();
        _diagnostics?.Dispose();
        _workspace?.Dispose();
        await Task.Yield();
        return _shutdownRequested ? 0 : 1;
    }

    // ------------------------------------------------------------------ requests

    private void StartRequest(JsonNode id, string method, JsonNode? @params)
    {
        string key = id.ToJsonString();
        var cts = CancellationTokenSource.CreateLinkedTokenSource(_shutdown.Token);
        _pending[key] = cts;

        // initialize / shutdown are answered in order, right here
        if (method is "initialize" or "shutdown")
        {
            try { _rpc.Respond(id, method == "initialize" ? Initialize(@params) : Shutdown()); }
            catch (Exception ex) { _rpc.RespondError(id, RpcException.InternalError, ex.Message); }
            _pending.TryRemove(key, out _);
            return;
        }
        if (!_initialized)
        {
            _rpc.RespondError(id, RpcException.ServerNotInitialized, "initialize first");
            _pending.TryRemove(key, out _);
            return;
        }

        _ = Task.Run(async () =>
        {
            try
            {
                var result = await HandleRequestAsync(method, @params, cts.Token);
                if (cts.IsCancellationRequested) _rpc.RespondError(id, RpcException.RequestCancelled, "cancelled");
                else _rpc.Respond(id, result);
            }
            catch (OperationCanceledException)
            {
                _rpc.RespondError(id, RpcException.RequestCancelled, "cancelled");
            }
            catch (RpcException ex)
            {
                _rpc.RespondError(id, ex.Code, ex.Message);
            }
            catch (Exception ex)
            {
                Log($"{method} failed: {ex}");
                _rpc.RespondError(id, RpcException.InternalError, ex.Message);
            }
            finally
            {
                if (_pending.TryRemove(key, out var c)) c.Dispose();
            }
        });
    }

    private async Task<JsonNode?> HandleRequestAsync(string method, JsonNode? p, CancellationToken ct)
    {
        var f = _features!;
        switch (method)
        {
            case "textDocument/completion":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                return doc == null ? EmptyCompletion() : await f.Completion.CompleteAsync(doc, pos, p?["context"], ct);
            }
            case "completionItem/resolve":
                return await f.Completion.ResolveAsync(p?.DeepClone() as JsonObject ?? new JsonObject(), ct);
            case "multiEngine/completionEdit":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                return doc == null ? null : await f.Completion.EditAsync(doc, pos, p?["item"], ct);
            }
            case "textDocument/hover":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                return doc == null ? null : await f.Hover.HoverAsync(doc, pos, ct);
            }
            case "textDocument/signatureHelp":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                return doc == null ? null : await f.SignatureHelp.HelpAsync(doc, pos, ct);
            }
            case "textDocument/definition":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                return doc == null ? new JsonArray() : await f.Navigation.DefinitionAsync(doc, pos, ct);
            }
            case "textDocument/references":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                bool includeDeclaration = (bool?)p?["context"]?["includeDeclaration"] ?? true;
                return doc == null ? new JsonArray() : await f.Navigation.ReferencesAsync(doc, pos, includeDeclaration, ct);
            }
            case "textDocument/documentHighlight":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                return doc == null ? new JsonArray() : await f.Navigation.HighlightsAsync(doc, pos, ct);
            }
            case "textDocument/prepareRename":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                return doc == null ? null : await f.Rename.PrepareAsync(doc, pos, ct);
            }
            case "textDocument/rename":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                string newName = (string?)p?["newName"] ?? throw new RpcException(RpcException.InvalidParams, "newName");
                return doc == null ? null : await f.Rename.RenameAsync(doc, pos, newName, ct);
            }
            case "textDocument/formatting":
            {
                var doc = await DocumentOf(p, ct);
                return doc == null ? new JsonArray() : await f.Formatting.FormatAsync(doc, null, ct);
            }
            case "textDocument/rangeFormatting":
            {
                var doc = await DocumentOf(p, ct);
                if (doc == null) return new JsonArray();
                var text = await doc.GetTextAsync(ct);
                return await f.Formatting.FormatAsync(doc, _positions.ToSpan(text, p?["range"]), ct);
            }
            case "textDocument/codeAction":
            {
                var doc = await DocumentOf(p, ct);
                if (doc == null) return new JsonArray();
                var text = await doc.GetTextAsync(ct);
                return await f.CodeActions.ActionsAsync(doc, _positions.ToSpan(text, p?["range"]), ct);
            }
            case "textDocument/semanticTokens/full":
            {
                var doc = await DocumentOf(p, ct);
                return doc == null ? new JsonObject { ["data"] = new JsonArray() } : await f.SemanticTokens.TokensAsync(doc, ct);
            }
            case "textDocument/documentSymbol":
            {
                var doc = await DocumentOf(p, ct);
                return doc == null ? new JsonArray() : await f.Navigation.DocumentSymbolsAsync(doc, ct);
            }
            case "workspace/symbol":
                await _loadTask.WaitAsync(ct);
                return await f.Navigation.WorkspaceSymbolsAsync((string?)p?["query"] ?? "", ct);
            case "multiEngine/docUrl":
            {
                var (doc, pos) = await DocumentAndPosition(p, ct);
                if (doc == null) return null;
                var url = await f.DocLinks.UrlAtAsync(doc, pos, ct);
                return url == null ? null : new JsonObject { ["url"] = url };
            }
            case "multiEngine/check":
            {
                await _loadTask.WaitAsync(ct);
                var paths = (p?["paths"] as JsonArray)?.Select(n => Uris.ToPathOrPath((string)n!)).ToList();
                var minimum = ((string?)p?["minSeverity"]) switch
                {
                    "error" => DiagnosticSeverity.Error,
                    "info" => DiagnosticSeverity.Info,
                    _ => DiagnosticSeverity.Warning,
                };
                return await f.Agent.CheckAsync(paths, minimum, (int?)p?["max"] ?? 100, ct);
            }
            case "multiEngine/outline":
            {
                await _loadTask.WaitAsync(ct);
                string path = Uris.ToPathOrPath((string?)p?["path"] ?? throw new RpcException(RpcException.InvalidParams, "path"));
                return await f.Agent.OutlineAsync(path, (bool?)p?["docs"] ?? false, ct);
            }
            case "multiEngine/find":
            {
                await _loadTask.WaitAsync(ct);
                string query = (string?)p?["query"] ?? throw new RpcException(RpcException.InvalidParams, "query");
                return await f.Agent.FindAsync(query, (bool?)p?["references"] ?? false, (int?)p?["limit"] ?? 50, ct);
            }
            default:
                throw new RpcException(RpcException.MethodNotFound, $"unknown method {method}");
        }
    }

    private static JsonObject EmptyCompletion() => new() { ["isIncomplete"] = false, ["items"] = new JsonArray() };

    private async Task<Document?> DocumentOf(JsonNode? p, CancellationToken ct)
    {
        string? uri = (string?)p?["textDocument"]?["uri"];
        if (uri == null) throw new RpcException(RpcException.InvalidParams, "textDocument.uri");
        string path = Uris.ToPath(uri);
        // the first requests may come while the projects load: wait for them
        if (!_loadTask.IsCompleted) await _loadTask.WaitAsync(ct);
        return _workspace!.GetDocument(path);
    }

    private async Task<(Document? Doc, int Position)> DocumentAndPosition(JsonNode? p, CancellationToken ct)
    {
        var doc = await DocumentOf(p, ct);
        if (doc == null) return (null, 0);
        var text = await doc.GetTextAsync(ct);
        return (doc, _positions.ToOffset(text, p?["position"]));
    }

    // ------------------------------------------------------------------ lifecycle

    private JsonNode Initialize(JsonNode? p)
    {
        string? root = (string?)p?["rootUri"] is { } rootUri ? Uris.ToPath(rootUri) : (string?)p?["rootPath"];
        root ??= (string?)p?["workspaceFolders"]?[0]?["uri"] is { } folder ? Uris.ToPath(folder) : null;
        root ??= Environment.CurrentDirectory;

        var options = p?["initializationOptions"];
        if ((string?)options?["engineDir"] is { Length: > 0 } engine) _engineDir = Path.GetFullPath(engine);
        if ((string?)options?["language"] is { Length: > 0 } language) _language = language;

        var encodings = p?["capabilities"]?["general"]?["positionEncodings"] as JsonArray;
        _positions.Utf8 = encodings?.Any(e => (string?)e == "utf-8") == true;

        _workspace = new GameWorkspace(root, _engineDir);
        var docLinks = new DocLinks(_engineDir, () => _language);
        _features = new FeatureContext(_workspace, _positions, docLinks);
        _diagnostics = new DiagnosticsPublisher(_workspace, _positions, docLinks, (uri, items) =>
            _rpc.Notify("textDocument/publishDiagnostics", new JsonObject { ["uri"] = uri, ["diagnostics"] = items }));
        _initialized = true;

        return new JsonObject
        {
            ["capabilities"] = new JsonObject
            {
                ["positionEncoding"] = _positions.Utf8 ? "utf-8" : "utf-16",
                ["textDocumentSync"] = new JsonObject { ["openClose"] = true, ["change"] = 2, ["save"] = new JsonObject { ["includeText"] = false } },
                ["completionProvider"] = new JsonObject
                {
                    ["triggerCharacters"] = new JsonArray(".", "<", "[", "(", " ", "\"", "#", "/"),
                    ["resolveProvider"] = true,
                },
                ["hoverProvider"] = true,
                ["signatureHelpProvider"] = new JsonObject
                {
                    ["triggerCharacters"] = new JsonArray("(", ",", "<", "["),
                    ["retriggerCharacters"] = new JsonArray(","),
                },
                ["definitionProvider"] = true,
                ["referencesProvider"] = true,
                ["documentHighlightProvider"] = true,
                ["renameProvider"] = new JsonObject { ["prepareProvider"] = true },
                ["documentFormattingProvider"] = true,
                ["documentRangeFormattingProvider"] = true,
                ["codeActionProvider"] = new JsonObject { ["codeActionKinds"] = new JsonArray("quickfix") },
                ["documentSymbolProvider"] = true,
                ["workspaceSymbolProvider"] = true,
                ["semanticTokensProvider"] = new JsonObject
                {
                    ["legend"] = new JsonObject
                    {
                        ["tokenTypes"] = new JsonArray(SemanticTokensFeature.TokenTypes.Select(t => (JsonNode?)t).ToArray()),
                        ["tokenModifiers"] = new JsonArray(SemanticTokensFeature.TokenModifiers.Select(t => (JsonNode?)t).ToArray()),
                    },
                    ["full"] = true,
                },
                ["experimental"] = new JsonObject
                {
                    ["multiEngine"] = new JsonObject { ["docUrl"] = true, ["completionEdit"] = true, ["status"] = true, ["agent"] = true },
                },
            },
            ["serverInfo"] = new JsonObject { ["name"] = "Multi Engine C#", ["version"] = typeof(LanguageServer).Assembly.GetName().Version?.ToString() },
        };
    }

    private JsonNode? Shutdown()
    {
        _shutdownRequested = true;
        return null;
    }

    private void StartLoading()
    {
        var workspace = _workspace!;
        Status("loading", $"Loading C# projects of {Path.GetFileName(workspace.Root)}...");
        _loadTask = Task.Run(async () =>
        {
            try
            {
                await workspace.LoadAsync(_shutdown.Token);
                foreach (var warning in workspace.Warnings) Log(warning, 2);
                int projects = workspace.Solution.ProjectIds.Count;
                Status(workspace.Warnings.Count == 0 ? "ready" : "warning",
                    workspace.Warnings.Count == 0 ? $"C#: {projects} projects" : workspace.Warnings[0], projects);
                // warm up: the first completion / hover is much faster with compilations ready
                foreach (var project in workspace.Solution.Projects) await project.GetCompilationAsync(_shutdown.Token);
            }
            catch (OperationCanceledException) { }
            catch (Exception ex)
            {
                Log($"loading failed: {ex}");
                Status("error", $"C# projects could not be loaded: {ex.Message}");
            }
        });
    }

    private void ScheduleReload()
    {
        if (Interlocked.Exchange(ref _reloadScheduled, 1) == 1) return;
        _ = Task.Run(async () =>
        {
            await Task.Delay(800, _shutdown.Token);  // a build writes many files: wait until it settles
            Interlocked.Exchange(ref _reloadScheduled, 0);
            await _loadTask;
            StartLoading();
        });
    }

    private void Status(string state, string message, int projects = 0) =>
        _rpc.Notify("multiEngine/status", new JsonObject { ["state"] = state, ["message"] = message, ["projects"] = projects });

    private void Log(string message, int type = 4)
    {
        try { _rpc.Notify("window/logMessage", new JsonObject { ["type"] = type, ["message"] = message }); }
        catch (IOException) { }
        Console.Error.WriteLine(message);
    }

    // ------------------------------------------------------------------ notifications

    private void HandleNotification(string method, JsonNode? p)
    {
        switch (method)
        {
            case "initialized":
                StartLoading();
                break;
            case "$/cancelRequest":
                if (p?["id"] is { } cancelId && _pending.TryGetValue(cancelId.ToJsonString(), out var cts)) cts.Cancel();
                break;
            case "textDocument/didOpen":
            {
                var doc = p!["textDocument"]!;
                string path = Uris.ToPath((string)doc["uri"]!);
                _workspace!.Open(path, SourceText.From((string?)doc["text"] ?? ""));
                _diagnostics!.Touch(path);
                break;
            }
            case "textDocument/didChange":
            {
                string path = Uris.ToPath((string)p!["textDocument"]!["uri"]!);
                var text = _workspace!.OpenText(path) ?? GameWorkspace.ReadText(path);
                foreach (var change in p["contentChanges"]!.AsArray())
                {
                    string newText = (string?)change!["text"] ?? "";
                    if (change["range"] is { } range)
                        text = text.WithChanges(new TextChange(_positions.ToSpan(text, range), newText));
                    else
                        text = SourceText.From(newText);
                }
                _workspace.Change(path, text);
                _diagnostics!.Touch(path);
                break;
            }
            case "textDocument/didClose":
            {
                string path = Uris.ToPath((string)p!["textDocument"]!["uri"]!);
                _workspace!.Close(path);
                _diagnostics!.Forget(path);
                break;
            }
            case "textDocument/didSave":
                break;
            case "workspace/didChangeWatchedFiles":
            {
                bool reload = false;
                foreach (var change in p?["changes"]?.AsArray() ?? new JsonArray())
                {
                    string path = Uris.ToPath((string)change!["uri"]!);
                    bool deleted = (int?)change["type"] == 3;
                    reload |= _workspace!.FileChanged(path, deleted);
                }
                if (reload) ScheduleReload();
                break;
            }
            case "workspace/didChangeConfiguration":
                if ((string?)p?["settings"]?["language"] is { Length: > 0 } language) _language = language;
                break;
            case "multiEngine/reload":
                ScheduleReload();
                break;
        }
    }
}
