using System.Collections.Concurrent;
using System.Text.Json.Nodes;
using MultiEngine.Authentication.Providers;
using MultiEngine.Interop;
using MultiEngine.Runtime;

namespace MultiEngine.Authentication;

/// <summary>
/// The C# side of package me.auth as the engine sees it: finds providers and the game's rules in the
/// loaded types, and answers the netcode (servers verifying players, clients asking for credentials;
/// requests from me.scripting.dotnet's ManagedAuth.cpp).
/// </summary>
public sealed class AuthPackage : ManagedPackage
{
    private static readonly ConcurrentDictionary<nint, ServerAuth> s_servers = new();

    /// <summary>"me.auth".</summary>
    public override string Id => "me.auth";

    internal static IReadOnlyDictionary<nint, ServerAuth> Servers => s_servers;

    /// <inheritdoc/>
    public override void OnTypesLoaded(IReadOnlyList<Type> types)
    {
        // The engine's own providers are always there, whatever assembly list the engine passes.
        AuthRegistry.Scan(types.Concat(typeof(AuthPackage).Assembly.GetTypes()));
        if (AuthRegistry.Current.BanStore is { } store) AuthServer.Bans.UseStore(store);
    }

    /// <inheritdoc/>
    public override void OnTypesUnloading() => AuthRegistry.Forget();

    /// <inheritdoc/>
    public override string? HandleRequest(string json)
    {
        JsonObject request;
        try { request = JsonNode.Parse(json) as JsonObject ?? new JsonObject(); }
        catch (System.Text.Json.JsonException) { return Fail("bad request"); }
        string op = (string?)request["op"] ?? "";
        try
        {
            if (!EngineEnvironment.ModuleEnabled(Id)) return Fail("the me.auth package is disabled in this project");
            return op switch
            {
                "server.start" => StartServer(Process(request)),
                "server.stop" => StopServer(Process(request)),
                "server.begin" => WithServer(request, s =>
                {
                    byte[] credential = Convert.FromBase64String((string?)request["credential"] ?? "");
                    s.Begin(Client(request), (string?)request["provider"] ?? "", credential);
                }),
                "server.cancel" => WithServer(request, s => s.Cancel(Client(request))),
                "server.ended" => WithServer(request, s => s.Ended(Client(request))),
                "server.admin" => s_servers.TryGetValue(Process(request), out var admin)
                    ? admin.Admin(request["command"] as JsonObject ?? new JsonObject()).ToJsonString()
                    : "{\"ok\":false,\"handled\":false}",
                "build.side" => BuildSide((string?)request["side"] ?? "client", (string?)request["platform"] ?? "Windows"),
                "editor.providers" => EditorProviders(),
                "editor.generateKeys" => GenerateKeys(),
                "client.start" => StartClient((int)Client(request)),
                "client.stop" => Ok(() => Auth.Client((int)Client(request)).HostStopped()),
                "client.poll" => Auth.Client((int)Client(request)).Poll().ToJsonString(),
                "client.welcomed" => Ok(() => Auth.Client((int)Client(request)).Welcomed(
                    Account.FromJson(request["account"]?.ToJsonString()) ?? new Account("unknown:0", "", ""),
                    Convert.FromBase64String((string?)request["ticket"] ?? ""))),
                "client.rejected" => Ok(() => Auth.Client((int)Client(request)).Rejected(
                    (string?)request["code"] ?? "", (string?)request["reason"] ?? "", (string?)request["details"] ?? "")),
                _ => Fail($"unknown request {op}"),
            };
        }
        catch (Exception ex) when (ex is FormatException or InvalidOperationException or AuthException)
        {
            return Fail(ex.Message);
        }
    }

    // ------------------------------------------------------------------ servers

    private static unsafe string StartServer(nint process)
    {
        var config = AuthConfig.ForThisProcess();
        DevAccounts.Names = config.DevAccounts;
        // Play mode: a new session signs its test clients in from scratch. What they kept from the last
        // session (a session ticket of a server that is gone, a refusal) is of no use to this one.
        if (!config.IsBuild) Auth.ResetClients();
        var server = new ServerAuth(config,
            complete: (client, decision) =>
            {
                using var text = new Utf8String(decision.ToJson());
                if (Native.Api != null) Native.Api->ProcessAuthComplete((void*)process, client, text.Ptr);
            },
            reject: (client, code, reason) =>
            {
                using var c = new Utf8String(code);
                using var r = new Utf8String(reason);
                using var d = new Utf8String("");
                if (Native.Api != null) Native.Api->ProcessReject((void*)process, client, c.Ptr, r.Ptr, d.Ptr);
            },
            AuthServer.Bans);
        if (s_servers.TryRemove(process, out var old)) old.Stop();  // a new server at the same address
        s_servers[process] = server;
        string providers = server.Accepted.Count == 0 ? "none: every player is refused" : string.Join(", ", server.Accepted.Where(p => p != "session"));
        if (server.Accepted.Count == 0)
            Log.Error($"auth: no sign-in is set up for {(config.IsBuild ? "game builds" : "play mode")} (Project Settings → Auth): every player is refused");
        else
            Log.Info($"auth: players sign in with {providers} (game id \"{config.Game.Id}\")");
        return new JsonObject { ["ok"] = true, ["providers"] = new JsonArray(server.Accepted.Select(p => (JsonNode?)p).ToArray()) }.ToJsonString();
    }

    private static string StopServer(nint process)
    {
        if (s_servers.TryRemove(process, out var server)) server.Stop();
        return "{\"ok\":true}";
    }

    private static string WithServer(JsonObject request, Action<ServerAuth> action)
    {
        if (!s_servers.TryGetValue(Process(request), out var server)) return Fail("this server has no sign-in running");
        action(server);
        return "{\"ok\":true}";
    }

    // ------------------------------------------------------------------ clients

    private static string StartClient(int index)
    {
        var config = AuthConfig.ForThisProcess();
        DevAccounts.Names = config.DevAccounts;
        Auth.Client(index).HostStarted();
        return "{\"ok\":true}";
    }

    // ------------------------------------------------------------------ the editor: game builds, Project Settings → Auth

    /// <summary>
    /// What a game build's side gets: the Auth settings (the client's without any provider's server-only
    /// settings and without the session key) and the providers' files (the Steam library).
    /// </summary>
    internal static string BuildSide(string side, string platform)
    {
        var section = (EngineEnvironment.Section(AuthConfig.Section)?.DeepClone() as JsonObject) ?? new JsonObject();
        bool client = side == "client";
        if (client)
        {
            (section["session"] as JsonObject)?.Remove("key");
            if (section["providers"] is JsonObject providers)
                foreach (var (id, node) in providers.ToList())
                    if (node is JsonObject settings && AuthRegistry.Provider(id) is { } provider)
                        foreach (string secret in provider.ServerOnlySettings) settings.Remove(secret);
        }
        var files = new JsonArray();
        var config = AuthConfig.Read(section, isBuild: true, EngineEnvironment.ProductName, _ => null);
        foreach (string id in config.ServerProviders.Concat(config.ClientProviders).Distinct())
        {
            if (AuthRegistry.Provider(id) is not { } provider) continue;
            foreach (var file in provider.BuildFiles(config.SettingsOf(id), side, platform))
                files.Add(new JsonObject { ["from"] = file.From, ["to"] = file.To, ["why"] = file.Why });
        }
        return new JsonObject { ["ok"] = true, ["auth"] = section, ["files"] = files }.ToJsonString();
    }

    /// <summary>The providers the loaded packages and scripts have, for the settings page.</summary>
    private static string EditorProviders()
    {
        var list = new JsonArray();
        foreach (var (id, provider) in AuthRegistry.Current.Providers.OrderBy(p => p.Key))
            list.Add(new JsonObject
            {
                ["id"] = id,
                ["insecure"] = provider.Insecure,
                ["serverOnly"] = new JsonArray(provider.ServerOnlySettings.Select(s => (JsonNode?)s).ToArray()),
                ["assembly"] = provider.GetType().Assembly.GetName().Name,
            });
        return new JsonObject { ["ok"] = true, ["providers"] = list }.ToJsonString();
    }

    /// <summary>A new ES256 key pair for an account service (the private key never goes into the project).</summary>
    private static string GenerateKeys()
    {
        using var key = System.Security.Cryptography.ECDsa.Create(System.Security.Cryptography.ECCurve.NamedCurves.nistP256);
        return new JsonObject
        {
            ["ok"] = true,
            ["privateKey"] = key.ExportPkcs8PrivateKeyPem(),
            ["publicKey"] = key.ExportSubjectPublicKeyInfoPem(),
        }.ToJsonString();
    }

    // ------------------------------------------------------------------ helpers

    private static nint Process(JsonObject request) =>
        ulong.TryParse((string?)request["process"], out ulong p) ? (nint)p : throw new FormatException("no process");

    private static uint Client(JsonObject request) => (uint?)request["client"] ?? throw new FormatException("no client");

    private static string Ok(Action action)
    {
        action();
        return "{\"ok\":true}";
    }

    private static string Fail(string why) => new JsonObject { ["ok"] = false, ["error"] = why }.ToJsonString();
}
