using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// The sign-in of one client (one per test client in play mode, one in a game build). The netcode
/// asks it every frame while the client is offline (<see cref="Poll"/>); it answers with a credential
/// once it has one: silently (a session ticket, Steam, a stored refresh token) or after the game's
/// login screen called <see cref="Auth.LoginAsync"/>.
/// </summary>
internal sealed class ClientAuth
{
    private readonly object _lock = new();
    private readonly int _index;
    private (string Provider, Credential Credential)? _ready;
    private Task? _acquiring;
    private CancellationTokenSource _cancel = new();
    private bool _needsUser;
    private bool _connected;
    private bool _hostActive;
    private bool _handedOut;  // a credential went to this connection and the server has not answered yet
    private string _lastProvider = "";
    private byte[]? _sessionTicket;
    private DateTimeOffset _sessionExpires;
    private TaskCompletionSource<LoginResult>? _login;

    public ClientAuth(int index, Func<AuthConfig> config, SecureStore store)
    {
        _index = index;
        Config = config;
        Store = store;
    }

    public Func<AuthConfig> Config { get; }
    public SecureStore Store { get; }
    public AuthState State { get; private set; } = AuthState.SignedOut;
    public Account? Account { get; private set; }
    public AuthError? LastError { get; private set; }
    public string? PendingName { get; private set; }
    /// <summary>Grows with every change of State (cheap change detection for UI).</summary>
    public int Version { get; private set; }

    // ------------------------------------------------------------------ the netcode (ICredentialSource)

    /// <summary>A client (ClientHost) of this index was created: a new attempt to connect.</summary>
    public void HostStarted()
    {
        lock (_lock)
        {
            _hostActive = true;
            _connected = false;
            _handedOut = false;
            // A refusal the player has to act on (wrong password, banned, update the game): no silent retry.
            if (LastError is { } error && RejectCodes.NeedsPlayer(error.Code) && _ready is null) _needsUser = true;
        }
    }

    public void HostStopped()
    {
        TaskCompletionSource<LoginResult>? login = null;
        AuthError? error = null;
        lock (_lock)
        {
            // The connection ended after a credential went out but before the server answered (welcome or
            // refusal): nothing listens at the address, or the network does not reach it. The player sees why
            // (the login screen) instead of a client that keeps "signing in" without end.
            if (_hostActive && _handedOut && !_connected)
            {
                error = LastError = new AuthError(RejectCodes.ServerUnreachable, "");
                _needsUser = true;
                login = _login;
                _login = null;
                SetState(AuthState.Failed);
            }
            _hostActive = false;
            _connected = false;
            _handedOut = false;
        }
        if (login is not null && error is not null) login.TrySetResult(LoginResult.Failure(error));
    }

    /// <summary>"ready" (+ provider, credential), "pending", "needsUser" or "none".</summary>
    public JsonObject Poll()
    {
        lock (_lock)
        {
            if (Answer() is { } answer) return answer;
            if (Config().ClientProviders.Count == 0) return new JsonObject { ["state"] = "none" };
            _acquiring = AcquireSilentlyAsync(_cancel.Token);
            // A provider that answers at once (dev, a session ticket) is ready this frame.
            return Answer() ?? new JsonObject { ["state"] = "pending" };
        }
    }

    /// <summary>What there is to say without starting anything (null: nothing yet, nothing running).</summary>
    private JsonObject? Answer()
    {
        {
            if (_ready is { } ready)
            {
                _ready = null;
                _lastProvider = ready.Provider;
                _handedOut = true;
                SetState(AuthState.SigningIn);
                return new JsonObject { ["state"] = "ready", ["provider"] = ready.Provider, ["credential"] = Convert.ToBase64String(ready.Credential.Bytes) };
            }
            if (_acquiring is { IsCompleted: false }) return new JsonObject { ["state"] = "pending" };
            if (_needsUser) return new JsonObject { ["state"] = "needsUser" };
            return null;
        }
    }

    public void Welcomed(Account account, byte[] ticket)
    {
        TaskCompletionSource<LoginResult>? login;
        lock (_lock)
        {
            _connected = true;
            _handedOut = false;
            _needsUser = false;
            Account = account;
            LastError = null;
            if (ticket.Length > 0)
            {
                _sessionTicket = ticket;
                _sessionExpires = SessionTickets.ExpiryOf(ticket) ?? AuthClock.Now.AddMinutes(5);
            }
            login = _login;
            _login = null;
            SetState(AuthState.SignedIn);
        }
        login?.TrySetResult(LoginResult.Success(account));
    }

    public void Rejected(string code, string reason, string details)
    {
        TaskCompletionSource<LoginResult>? login;
        var error = new AuthError(code, reason, details.Length > 0 ? TryParse(details) : null);
        lock (_lock)
        {
            bool wasConnected = _connected;
            _connected = false;
            Account = null;
            LastError = error;
            if (_lastProvider == "session")
            {
                // The ticket did not work (expired, another server): sign in the normal way, silently first.
                _sessionTicket = null;
                _needsUser = false;
            }
            else if (code == RejectCodes.Kicked || code == RejectCodes.DuplicateLogin || code == RejectCodes.Shutdown)
            {
                _needsUser = !wasConnected || code == RejectCodes.DuplicateLogin;
            }
            else
            {
                _needsUser = RejectCodes.NeedsPlayer(code);
            }
            // A refused credential may be the stored one: providers get no second silent try with it.
            login = _login;
            _login = null;
            SetState(AuthState.Failed);
        }
        login?.TrySetResult(LoginResult.Failure(error));
    }

    // ------------------------------------------------------------------ the game (Auth)

    public async Task<LoginResult> LoginAsync(string? provider, IReadOnlyDictionary<string, string> parameters, CancellationToken cancel)
    {
        TaskCompletionSource<LoginResult> login;
        lock (_lock)
        {
            if (_connected) return LoginResult.Failure(new AuthError("already_signed_in", "already playing: sign out first"));
            _cancel.Cancel();
            _cancel = new CancellationTokenSource();
            _acquiring = null;
            _ready = null;
            _needsUser = true;  // until this login gives a credential
            login = _login = new TaskCompletionSource<LoginResult>(TaskCreationOptions.RunContinuationsAsynchronously);
            SetState(AuthState.SigningIn);
        }
        var config = Config();
        string id = provider ?? config.ClientProviders.FirstOrDefault(p => p != "session") ?? "";
        try
        {
            var credential = await AcquireAsync(id, interactive: true, parameters, CancellationTokenSource.CreateLinkedTokenSource(cancel, _cancel.Token).Token);
            if (credential is null) throw new AuthException("cancelled", "the sign-in was not completed");
            lock (_lock)
            {
                _ready = (id, credential);
                _needsUser = false;
                PendingName = credential.DisplayName;
            }
        }
        catch (Exception ex) when (ex is AuthException or OperationCanceledException or HttpRequestException)
        {
            var error = ex switch
            {
                AuthException a => new AuthError(a.Code, a.Message),
                HttpRequestException h => new AuthError(RejectCodes.AuthUnavailable, h.Message),
                _ => new AuthError("cancelled", "the sign-in was cancelled"),
            };
            lock (_lock)
            {
                LastError = error;
                if (_login == login) _login = null;
                SetState(AuthState.Failed);
            }
            return LoginResult.Failure(error);
        }
        // Not connecting at all (no client running): the credential waits for the next one.
        using var registration = cancel.Register(() => login.TrySetCanceled(cancel));
        try { return await login.Task; }
        catch (OperationCanceledException) { return LoginResult.Failure(new AuthError("cancelled", "the sign-in was cancelled")); }
    }

    public async Task LogoutAsync()
    {
        var config = Config();
        lock (_lock)
        {
            _cancel.Cancel();
            _cancel = new CancellationTokenSource();
            _acquiring = null;
            _ready = null;
            _sessionTicket = null;
            _needsUser = true;
            Account = null;
            LastError = null;
            SetState(AuthState.SignedOut);
        }
        foreach (string id in config.ClientProviders.Concat(config.ServerProviders).Distinct())
        {
            if (id == "session" || AuthRegistry.Provider(id) is not { } provider) continue;
            try { await provider.SignOutAsync(ContextFor(config, id, false, EmptyParameters)); }
            catch (Exception ex) { Log.Warn($"auth: signing out of {id}: {ex.Message}"); }
        }
    }

    // ------------------------------------------------------------------ acquiring credentials

    private static readonly IReadOnlyDictionary<string, string> EmptyParameters = new Dictionary<string, string>();

    private async Task AcquireSilentlyAsync(CancellationToken cancel)
    {
        var config = Config();
        foreach (string id in config.ClientProviders)
        {
            if (cancel.IsCancellationRequested) return;
            Credential? credential = null;
            try { credential = await AcquireAsync(id, interactive: false, EmptyParameters, cancel); }
            catch (Exception ex) when (ex is AuthException or HttpRequestException)
            {
                Log.Info($"auth: {id}: {ex.Message}");
                lock (_lock) LastError = ex is AuthException a ? new AuthError(a.Code, a.Message) : new AuthError(RejectCodes.AuthUnavailable, ex.Message);
            }
            catch (OperationCanceledException) { return; }
            if (credential is null) continue;
            lock (_lock)
            {
                if (cancel.IsCancellationRequested) return;
                _ready = (id, credential);
                PendingName = credential.DisplayName;
            }
            return;
        }
        lock (_lock)
            if (!cancel.IsCancellationRequested)
            {
                _needsUser = true;  // the game's login screen takes over
                if (State == AuthState.SigningIn) SetState(AuthState.SignedOut);
            }
    }

    private Task<Credential?> AcquireAsync(string id, bool interactive, IReadOnlyDictionary<string, string> parameters, CancellationToken cancel)
    {
        if (id == "session")
        {
            lock (_lock)
                return Task.FromResult(_sessionTicket is { } ticket && _sessionExpires > AuthClock.Now.AddSeconds(5) ? new Credential(ticket, Account?.DisplayName) : null);
        }
        if (AuthRegistry.Provider(id) is not { } provider)
            throw new AuthException(RejectCodes.AuthNotConfigured, $"the {id} sign-in is not available: enable its package");
        return provider.AcquireAsync(ContextFor(Config(), id, interactive, parameters), cancel);
    }

    private AcquireContext ContextFor(AuthConfig config, string id, bool interactive, IReadOnlyDictionary<string, string> parameters) =>
        new(id, config.SettingsOf(id), config.Game, _index, interactive, parameters, Store.For(id), p => Prompt = p);

    /// <summary>What the player has to do outside the game now (a device code), or null.</summary>
    public AuthPrompt? Prompt { get; private set; }

    private void SetState(AuthState state)
    {
        State = state;
        Version++;
    }

    private static JsonObject? TryParse(string json)
    {
        try { return JsonNode.Parse(json) as JsonObject; }
        catch (System.Text.Json.JsonException) { return null; }
    }
}
