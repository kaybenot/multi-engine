using System.Net;
using System.Net.Mail;
using System.Text.Json.Nodes;
using System.Threading.RateLimiting;
using AccountService.Mail;
using Microsoft.AspNetCore.HttpOverrides;
using Microsoft.AspNetCore.RateLimiting;

namespace AccountService;

/// <summary>The service: configuration, the endpoints, the background clean-up.</summary>
public static class AccountServiceApp
{
    public const string AccessAudienceSuffix = "#account";

    /// <summary>Builds the web application (Program.cs runs it; tests start it on a free port).</summary>
    public static WebApplication Build(string[] args, Action<WebApplicationBuilder>? configure = null)
    {
        var builder = WebApplication.CreateBuilder(new WebApplicationOptions { Args = args, ContentRootPath = AppContext.BaseDirectory });
        configure?.Invoke(builder);
        var options = builder.Configuration.GetSection("Accounts").Get<AccountOptions>() ?? new AccountOptions();
        options.ExpandEnvironment();
        if (options.GameIds.Count == 0) throw new InvalidOperationException("Accounts:GameIds: list the ids of your games (Project Settings → Auth → Game id)");

        builder.Services.AddSingleton(options);
        builder.Services.AddSingleton(new Store(options.Database));
        builder.Services.AddSingleton(new Lockout(options.LockAfterFailures, options.LockMinutes));
        builder.Services.AddSingleton(new MailTemplates(options.Mail, Path.Combine(AppContext.BaseDirectory, "Templates")));
        builder.Services.AddHttpClient();
        builder.Services.AddSingleton(sp => MailSenders.Create(options.Mail, sp.GetRequiredService<IHttpClientFactory>().CreateClient("mail"),
                                                               sp.GetRequiredService<ILoggerFactory>().CreateLogger("mail")));
        builder.Services.AddSingleton(sp => SigningKey.Load(options, builder.Environment.IsDevelopment(),
                                                            sp.GetRequiredService<ILoggerFactory>().CreateLogger("keys")));
        builder.Services.AddCors(c => c.AddDefaultPolicy(p =>
        {
            if (options.CorsOrigins.Count > 0) p.WithOrigins(options.CorsOrigins.ToArray()).AllowAnyHeader().WithMethods("GET", "POST", "PATCH", "DELETE");
        }));
        builder.Services.AddRateLimiter(r =>
        {
            r.RejectionStatusCode = StatusCodes.Status429TooManyRequests;
            r.AddPolicy("api", context => RateLimitPartition.GetFixedWindowLimiter(
                context.Connection.RemoteIpAddress?.ToString() ?? "?",
                _ => new FixedWindowRateLimiterOptions { PermitLimit = options.RequestsPerMinutePerAddress, Window = TimeSpan.FromMinutes(1) }));
        });
        if (options.BehindProxy)
            builder.Services.Configure<ForwardedHeadersOptions>(f =>
            {
                f.ForwardedHeaders = ForwardedHeaders.XForwardedFor | ForwardedHeaders.XForwardedProto;
                f.KnownNetworks.Clear();
                f.KnownProxies.Clear();
            });

        var app = builder.Build();
        if (options.BehindProxy) app.UseForwardedHeaders();
        bool development = app.Environment.IsDevelopment();
        // HTTPS only; plain HTTP just from this machine while developing.
        app.Use(async (context, next) =>
        {
            bool local = context.Connection.RemoteIpAddress is { } ip && IPAddress.IsLoopback(ip);
            if (!context.Request.IsHttps && !(development && local))
            {
                context.Response.StatusCode = StatusCodes.Status400BadRequest;
                await context.Response.WriteAsJsonAsync(Error("https_required", "use https"));
                return;
            }
            context.Response.Headers["X-Content-Type-Options"] = "nosniff";
            context.Response.Headers["Referrer-Policy"] = "no-referrer";
            await next();
        });
        app.UseCors();
        app.UseRateLimiter();
        if (options.ServeExamplePages)
        {
            app.UseDefaultFiles();
            app.UseStaticFiles();
        }
        Map(app);

        app.Lifetime.ApplicationStarted.Register(() =>
        {
            var store = app.Services.GetRequiredService<Store>();
            store.CreateTablesAsync().GetAwaiter().GetResult();
            var key = app.Services.GetRequiredService<SigningKey>();
            app.Logger.LogInformation("accounts: {Provider} database, games {Games}, mail by {Sender}; public key for Project Settings → Auth → ticket:\n{Key}",
                                      store.Provider, string.Join(", ", options.GameIds), options.Mail.Sender, key.PublicPem);
            var timer = new Timer(_ => store.PurgeAsync(Now()).ContinueWith(t => { if (t.Exception is { } e) app.Logger.LogWarning(e, "purge"); }),
                                  null, TimeSpan.FromMinutes(1), TimeSpan.FromHours(1));
            app.Lifetime.ApplicationStopping.Register(() => timer.Dispose());
        });
        return app;
    }

    // ------------------------------------------------------------------ endpoints

    private static void Map(WebApplication app)
    {
        var api = app.MapGroup("/api").RequireRateLimiting("api");
        app.MapGet("/.well-known/jwks.json", (SigningKey key) => Results.Json(key.Jwks()));
        api.MapGet("/health", () => Results.Json(new JsonObject { ["ok"] = true }));
        api.MapPost("/register", Register);
        api.MapPost("/confirm", Confirm);
        api.MapPost("/confirm/resend", ResendConfirmation);
        api.MapPost("/login", Login);
        api.MapPost("/refresh", Refresh);
        api.MapPost("/logout", Logout);
        api.MapPost("/logout-all", LogoutAll);
        api.MapPost("/password/forgot", ForgotPassword);
        api.MapPost("/password/reset", ResetPassword);
        api.MapPost("/password/change", ChangePassword);
        api.MapPost("/email/change", ChangeEmail);
        api.MapGet("/me", Me);
        api.MapPatch("/me", Rename);
        api.MapDelete("/me", DeleteAccount);
    }

    private static readonly IResult Accepted = Results.Json(new JsonObject { ["ok"] = true, ["message"] = "If the address can get mail, a message is on its way." }, statusCode: 202);

    private static async Task<IResult> Register(HttpRequest http, Store store, AccountOptions o, IMailSender mail, MailTemplates templates, ILogger<Store> log)
    {
        var body = await BodyAsync(http);
        string email = Normalize((string?)body["email"]), password = (string?)body["password"] ?? "";
        if (!ValidEmail(email)) return Fail("invalid_email", "that is not an email address");
        if (PasswordProblem(password, o) is { } problem) return Fail("weak_password", problem);
        string name = ((string?)body["name"] ?? "").Trim();
        if (name.Length == 0) name = email[..email.IndexOf('@')];
        if (name.Length > 32 || name.Any(char.IsControl)) return Fail("invalid_name", "a name has 1 to 32 characters");
        string lang = templates.LanguageOf((string?)body["lang"], http.Headers.AcceptLanguage);

        string hash = Passwords.Hash(password);  // always: an existing email answers just as slowly
        var account = new AccountRow(Secrets.NewId(), email, false, name, hash, Now());
        if (await store.InsertAccountAsync(account))
        {
            await SendLinkAsync(store, o, mail, templates, account, "confirm", null, lang, http.HttpContext.RequestAborted, log);
        }
        else
        {
            // Taken: the same answer (no telling who has an account), and a note to the owner.
            await SendSafeAsync(mail, templates.Render("already-registered", lang, email, new Dictionary<string, string> { ["link"] = $"{o.Website}/forgot.html" }),
                                log, http.HttpContext.RequestAborted);
        }
        return Accepted;
    }

    private static async Task<IResult> Confirm(HttpRequest http, Store store)
    {
        var body = await BodyAsync(http);
        var token = await store.UseEmailTokenAsync(Secrets.HashOf((string?)body["token"] ?? ""), Now());
        if (token is null || token.ExpiresAt < Now() || token.Purpose is not ("confirm" or "change_email"))
            return Fail("invalid_link", "the link has expired or was used already", 400);
        if (token.Purpose == "change_email")
        {
            if (token.NewEmail is null || await store.AccountByEmailAsync(token.NewEmail) is not null)
                return Fail("invalid_link", "that address is used by another account now", 400);
            await store.SetEmailAsync(token.AccountId, token.NewEmail);
        }
        else
        {
            await store.ConfirmEmailAsync(token.AccountId);
        }
        return Results.Json(new JsonObject { ["ok"] = true });
    }

    private static async Task<IResult> ResendConfirmation(HttpRequest http, Store store, AccountOptions o, IMailSender mail, MailTemplates templates, ILogger<Store> log)
    {
        var body = await BodyAsync(http);
        if (await store.AccountByEmailAsync(Normalize((string?)body["email"])) is { EmailConfirmed: false } account)
        {
            await store.ForgetEmailTokensAsync(account.Id, "confirm");
            await SendLinkAsync(store, o, mail, templates, account, "confirm", null, templates.LanguageOf((string?)body["lang"], http.Headers.AcceptLanguage),
                                http.HttpContext.RequestAborted, log);
        }
        return Accepted;
    }

    private static async Task<IResult> Login(HttpRequest http, Store store, AccountOptions o, SigningKey key, Lockout lockout)
    {
        var body = await BodyAsync(http);
        string email = Normalize((string?)body["email"]), password = (string?)body["password"] ?? "";
        string? gameId = (string?)body["gameId"];
        if (gameId is not null && !o.GameIds.Contains(gameId)) return Fail("unknown_game", $"this service issues no tickets for {gameId}");
        if (lockout.Locked(email)) return Fail("account_locked", "too many attempts: wait a few minutes", 429);
        var account = await store.AccountByEmailAsync(email);
        if (account is null) Passwords.Waste(password);
        if (account is null || !Passwords.Verify(password, account.PasswordHash))
        {
            lockout.Failed(email);
            return Fail("invalid_credentials", "wrong email or password", 401);
        }
        lockout.Succeeded(email);
        if (o.RequireConfirmedEmail && !account.EmailConfirmed)
            return Fail("email_not_confirmed", "confirm your email address first: we sent you a link", 403);
        string refresh = Secrets.NewToken();
        long now = Now();
        await store.InsertSessionAsync(Secrets.NewId(), account.Id, Secrets.HashOf(refresh), now, now + o.RefreshLifetimeDays * 86_400_000L, Client(http));
        return Results.Json(Tokens(account, refresh, gameId, o, key));
    }

    private static async Task<IResult> Refresh(HttpRequest http, Store store, AccountOptions o, SigningKey key, ILogger<Store> log)
    {
        var body = await BodyAsync(http);
        string? gameId = (string?)body["gameId"];
        if (gameId is not null && !o.GameIds.Contains(gameId)) return Fail("unknown_game", $"this service issues no tickets for {gameId}");
        var session = await store.SessionByTokenAsync(Secrets.HashOf((string?)body["refreshToken"] ?? ""));
        long now = Now();
        if (session is null) return Fail("invalid_refresh_token", "signed out", 401);
        if (session.RevokedAt is not null)
        {
            if (session.ReplacedBy is not null)
            {
                // A refresh token used twice: someone else has a copy. Sign the account out everywhere.
                log.LogWarning("refresh token reuse for account {Account}: every session revoked", session.AccountId);
                await store.RevokeAllSessionsAsync(session.AccountId, now);
            }
            return Fail("invalid_refresh_token", "signed out", 401);
        }
        if (session.ExpiresAt < now) return Fail("invalid_refresh_token", "the sign-in has expired", 401);
        var account = await store.AccountAsync(session.AccountId);
        if (account is null) return Fail("invalid_refresh_token", "the account is gone", 401);
        if (o.RequireConfirmedEmail && !account.EmailConfirmed) return Fail("email_not_confirmed", "confirm your email address first", 403);
        string next = Secrets.NewToken(), nextId = Secrets.NewId();
        if (!await store.RevokeSessionAsync(session.Id, now, nextId)) return Fail("invalid_refresh_token", "signed out", 401);
        await store.InsertSessionAsync(nextId, account.Id, Secrets.HashOf(next), now, now + o.RefreshLifetimeDays * 86_400_000L, Client(http));
        return Results.Json(Tokens(account, next, gameId, o, key));
    }

    private static async Task<IResult> Logout(HttpRequest http, Store store)
    {
        var body = await BodyAsync(http);
        if (await store.SessionByTokenAsync(Secrets.HashOf((string?)body["refreshToken"] ?? "")) is { RevokedAt: null } session)
            await store.RevokeSessionAsync(session.Id, Now(), null);
        return Results.Json(new JsonObject { ["ok"] = true });
    }

    private static async Task<IResult> LogoutAll(HttpRequest http, Store store, AccountOptions o, SigningKey key)
    {
        if (await SignedInAsync(http, store, o, key) is not { } account) return Unauthorized();
        await store.RevokeAllSessionsAsync(account.Id, Now());
        return Results.Json(new JsonObject { ["ok"] = true });
    }

    private static async Task<IResult> ForgotPassword(HttpRequest http, Store store, AccountOptions o, IMailSender mail, MailTemplates templates, ILogger<Store> log)
    {
        var body = await BodyAsync(http);
        if (await store.AccountByEmailAsync(Normalize((string?)body["email"])) is { } account)
        {
            await store.ForgetEmailTokensAsync(account.Id, "reset");
            await SendLinkAsync(store, o, mail, templates, account, "reset", null, templates.LanguageOf((string?)body["lang"], http.Headers.AcceptLanguage),
                                http.HttpContext.RequestAborted, log);
        }
        return Accepted;
    }

    private static async Task<IResult> ResetPassword(HttpRequest http, Store store, AccountOptions o)
    {
        var body = await BodyAsync(http);
        string password = (string?)body["password"] ?? "";
        if (PasswordProblem(password, o) is { } problem) return Fail("weak_password", problem);
        var token = await store.UseEmailTokenAsync(Secrets.HashOf((string?)body["token"] ?? ""), Now());
        if (token is null || token.ExpiresAt < Now() || token.Purpose != "reset") return Fail("invalid_link", "the link has expired or was used already", 400);
        await store.SetPasswordAsync(token.AccountId, Passwords.Hash(password));
        await store.ConfirmEmailAsync(token.AccountId);  // the link proved the address
        await store.RevokeAllSessionsAsync(token.AccountId, Now());
        return Results.Json(new JsonObject { ["ok"] = true });
    }

    private static async Task<IResult> ChangePassword(HttpRequest http, Store store, AccountOptions o, SigningKey key)
    {
        if (await SignedInAsync(http, store, o, key) is not { } account) return Unauthorized();
        var body = await BodyAsync(http);
        if (!Passwords.Verify((string?)body["currentPassword"] ?? "", account.PasswordHash)) return Fail("invalid_credentials", "wrong password", 401);
        string password = (string?)body["newPassword"] ?? "";
        if (PasswordProblem(password, o) is { } problem) return Fail("weak_password", problem);
        await store.SetPasswordAsync(account.Id, Passwords.Hash(password));
        await store.RevokeAllSessionsAsync(account.Id, Now());
        return Results.Json(new JsonObject { ["ok"] = true });
    }

    private static async Task<IResult> ChangeEmail(HttpRequest http, Store store, AccountOptions o, SigningKey key, IMailSender mail, MailTemplates templates, ILogger<Store> log)
    {
        if (await SignedInAsync(http, store, o, key) is not { } account) return Unauthorized();
        var body = await BodyAsync(http);
        if (!Passwords.Verify((string?)body["password"] ?? "", account.PasswordHash)) return Fail("invalid_credentials", "wrong password", 401);
        string email = Normalize((string?)body["newEmail"]);
        if (!ValidEmail(email)) return Fail("invalid_email", "that is not an email address");
        string lang = templates.LanguageOf((string?)body["lang"], http.Headers.AcceptLanguage);
        if (await store.AccountByEmailAsync(email) is null)
        {
            await store.ForgetEmailTokensAsync(account.Id, "change_email");
            await SendLinkAsync(store, o, mail, templates, account, "change_email", email, lang, http.HttpContext.RequestAborted, log);
        }
        else
        {
            await SendSafeAsync(mail, templates.Render("already-registered", lang, email, new Dictionary<string, string> { ["link"] = $"{o.Website}/forgot.html" }),
                                log, http.HttpContext.RequestAborted);
        }
        return Accepted;
    }

    private static async Task<IResult> Me(HttpRequest http, Store store, AccountOptions o, SigningKey key) =>
        await SignedInAsync(http, store, o, key) is { } account ? Results.Json(AccountJson(account)) : Unauthorized();

    private static async Task<IResult> Rename(HttpRequest http, Store store, AccountOptions o, SigningKey key)
    {
        if (await SignedInAsync(http, store, o, key) is not { } account) return Unauthorized();
        string name = ((string?)(await BodyAsync(http))["name"] ?? "").Trim();
        if (name.Length is 0 or > 32 || name.Any(char.IsControl)) return Fail("invalid_name", "a name has 1 to 32 characters");
        await store.SetNameAsync(account.Id, name);
        return Results.Json(new JsonObject { ["ok"] = true });
    }

    private static async Task<IResult> DeleteAccount(HttpRequest http, Store store, AccountOptions o, SigningKey key, ILogger<Store> log)
    {
        if (await SignedInAsync(http, store, o, key) is not { } account) return Unauthorized();
        if (!Passwords.Verify((string?)(await BodyAsync(http))["password"] ?? "", account.PasswordHash)) return Fail("invalid_credentials", "wrong password", 401);
        await store.DeleteAccountAsync(account.Id);
        log.LogInformation("account {Account} deleted at its owner's request", account.Id);
        return Results.Json(new JsonObject { ["ok"] = true });
    }

    // ------------------------------------------------------------------ helpers

    private static JsonObject Tokens(AccountRow account, string refresh, string? gameId, AccountOptions o, SigningKey key)
    {
        long now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
        var answer = new JsonObject
        {
            ["refreshToken"] = refresh,
            ["accessToken"] = key.Sign(new JsonObject
            {
                ["iss"] = o.PublicUrl, ["sub"] = account.Id, ["aud"] = o.PublicUrl + AccessAudienceSuffix,
                ["iat"] = now, ["exp"] = now + o.AccessTokenMinutes * 60,
            }),
            ["account"] = AccountJson(account),
        };
        if (gameId is not null)
            answer["ticket"] = key.Sign(new JsonObject
            {
                ["iss"] = o.PublicUrl, ["sub"] = account.Id, ["aud"] = gameId, ["iat"] = now, ["exp"] = now + o.TicketLifetimeSeconds,
                ["jti"] = Secrets.NewToken(), ["name"] = account.Name, ["email"] = account.Email, ["email_verified"] = account.EmailConfirmed,
            });
        return answer;
    }

    private static JsonObject AccountJson(AccountRow a) => new() { ["id"] = a.Id, ["name"] = a.Name, ["email"] = a.Email, ["verified"] = a.EmailConfirmed };

    private static async Task<AccountRow?> SignedInAsync(HttpRequest http, Store store, AccountOptions o, SigningKey key)
    {
        string header = http.Headers.Authorization.ToString();
        if (!header.StartsWith("Bearer ", StringComparison.OrdinalIgnoreCase)) return null;
        var claims = key.Read(header[7..].Trim(), o.PublicUrl + AccessAudienceSuffix);
        return (string?)claims?["sub"] is { } id ? await store.AccountAsync(id) : null;
    }

    private static async Task SendLinkAsync(Store store, AccountOptions o, IMailSender mail, MailTemplates templates, AccountRow account, string purpose,
                                            string? newEmail, string lang, CancellationToken cancel, ILogger log)
    {
        string token = Secrets.NewToken();
        long expires = Now() + (purpose == "reset" ? o.ResetTokenMinutes * 60_000L : o.ConfirmTokenHours * 3_600_000L);
        await store.InsertEmailTokenAsync(Secrets.HashOf(token), account.Id, purpose, newEmail, expires);
        string page = purpose == "reset" ? "reset.html" : "confirm.html";
        var values = new Dictionary<string, string>
        {
            ["name"] = account.Name,
            ["link"] = $"{o.Website}/{page}?token={Uri.EscapeDataString(token)}",
            ["hours"] = o.ConfirmTokenHours.ToString(),
            ["minutes"] = o.ResetTokenMinutes.ToString(),
            ["email"] = newEmail ?? account.Email,
        };
        string template = purpose switch { "reset" => "reset", "change_email" => "change-email", _ => "confirm" };
        await SendSafeAsync(mail, templates.Render(template, lang, newEmail ?? account.Email, values), log, cancel);
    }

    // A mail that cannot be sent is logged; the answer stays the same (no telling which addresses exist).
    private static async Task SendSafeAsync(IMailSender mail, Mail.MailMessage message, ILogger log, CancellationToken cancel)
    {
        try { await mail.SendAsync(message, cancel); }
        catch (Exception ex) when (ex is InvalidOperationException or HttpRequestException or SmtpException or IOException)
        {
            log.LogError(ex, "cannot send \"{Subject}\"", message.Subject);
        }
    }

    private static async Task<JsonObject> BodyAsync(HttpRequest http)
    {
        try { return await http.ReadFromJsonAsync<JsonObject>() ?? new JsonObject(); }
        catch (Exception ex) when (ex is System.Text.Json.JsonException or InvalidOperationException) { return new JsonObject(); }
    }

    private static string Normalize(string? email) => (email ?? "").Trim().ToLowerInvariant();

    private static bool ValidEmail(string email)
    {
        if (email.Length is < 3 or > 254 || !email.Contains('@')) return false;
        try { return new MailAddress(email).Address == email; }
        catch (FormatException) { return false; }
    }

    private static string? PasswordProblem(string password, AccountOptions o) =>
        password.Length < o.MinPasswordLength ? $"a password has at least {o.MinPasswordLength} characters"
        : password.Length > 256 ? "a password has at most 256 characters" : null;

    private static string? Client(HttpRequest http) => http.Headers.UserAgent.ToString() is { Length: > 0 } ua ? ua[..Math.Min(ua.Length, 200)] : null;

    private static long Now() => DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();

    private static JsonObject Error(string code, string message) => new() { ["error"] = code, ["message"] = message };
    private static IResult Fail(string code, string message, int status = 400) => Results.Json(Error(code, message), statusCode: status);
    private static IResult Unauthorized() => Fail("unauthorized", "sign in first", 401);
}
