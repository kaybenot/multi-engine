using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using MultiEngine;
using MultiEngine.Authentication;

namespace MultiEngine.Tests;

// The providers of me.auth.ticket, me.auth.oidc and me.auth.webhook against local test servers.
internal static partial class Program
{
    private static readonly AuthGame s_game = new("my-game", "My Game", true);

    private static JsonObject Claims(string sub, int lifetime = 300, string aud = "my-game", string? jti = null, string? iss = null)
    {
        long now = AuthClock.Now.ToUnixTimeSeconds();
        var o = new JsonObject { ["sub"] = sub, ["aud"] = aud, ["iat"] = now, ["exp"] = now + lifetime, ["name"] = "Ala" };
        if (jti is not null) o["jti"] = jti;
        if (iss is not null) o["iss"] = iss;
        return o;
    }

    private static Verdict VerifyWith(IAuthProvider provider, string token, JsonObject settings, ReplayCache? replay = null) =>
        provider.VerifyAsync(new VerifyContext(provider.Id, Encoding.UTF8.GetBytes(token), new ProviderSettings(settings), s_game, new Player(1),
                                               replay ?? new ReplayCache()), default).GetAwaiter().GetResult();

    private static AcquireContext Acquire(IAuthProvider provider, JsonObject settings, SecureStore store, bool interactive,
                                          Dictionary<string, string>? parameters = null, Action<AuthPrompt?>? prompt = null) =>
        new(provider.Id, new ProviderSettings(settings), s_game, 0, interactive, parameters ?? new(), store, prompt);

    private static void AuthJwt()
    {
        using var ec = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        using var rsa = RSA.Create(2048);
        var ecKey = JwtKey.FromPem(ec.ExportSubjectPublicKeyInfoPem());
        var rsaKey = JwtKey.FromPem(rsa.ExportSubjectPublicKeyInfoPem());
        var rules = new JwtRules { Audiences = ["my-game"], Issuers = ["https://iss"] };

        var es = Jwt.Parse(Jwt.Sign(Claims("1", iss: "https://iss"), ec));
        Check(es.Algorithm == "ES256" && JwtValidator.Check(es, [ecKey], rules) is null, "ES256");
        var rs = Jwt.Parse(Jwt.Sign(Claims("1", iss: "https://iss"), rsa, "k1"));
        Check(rs.Algorithm == "RS256" && rs.KeyId == "k1" && JwtValidator.Check(rs, [rsaKey], rules) is null, "RS256");
        Check(JwtValidator.Check(es, [rsaKey], rules)?.Code == RejectCodes.AuthFailed, "a key of another kind does not verify");
        using var other = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(Claims("1", iss: "https://iss"), other)), [ecKey], rules) is { Reason: "bad token signature" }, "another key's signature");
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(Claims("1", iss: "https://evil"), ec)), [ecKey], rules)?.Reason.Contains("issuer") == true, "another issuer");
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(Claims("1", aud: "other", iss: "https://iss"), ec)), [ecKey], rules)?.Reason.Contains("audience") == true, "another audience");
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(Claims("1", lifetime: -120, iss: "https://iss"), ec)), [ecKey], rules)?.Code == RejectCodes.AuthExpired, "expired");
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(Claims("1", lifetime: -30, iss: "https://iss"), ec)), [ecKey], rules) is null, "within the clock skew");
        var future = Claims("1", iss: "https://iss");
        future["nbf"] = AuthClock.Now.ToUnixTimeSeconds() + 600;
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(future, ec)), [ecKey], rules)?.Reason.Contains("not valid yet") == true, "nbf in the future");
        var noExp = Claims("1", iss: "https://iss");
        noExp.Remove("exp");
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(noExp, ec)), [ecKey], rules)?.Reason.Contains("never expires") == true, "exp is required");
        // a fresh token (iat is whole seconds, and the tests above may take a while on a busy machine)
        var fresh = Jwt.Parse(Jwt.Sign(Claims("1", iss: "https://iss"), ec));
        Check(JwtValidator.Check(fresh, [ecKey], new JwtRules { MaxAge = TimeSpan.FromSeconds(5), ClockSkew = TimeSpan.Zero }) is null, "max age");
        var stale = Claims("1", iss: "https://iss");
        stale["iat"] = AuthClock.Now.ToUnixTimeSeconds() - 60;
        Check(JwtValidator.Check(Jwt.Parse(Jwt.Sign(stale, ec)), [ecKey], new JwtRules { MaxAge = TimeSpan.FromSeconds(5), ClockSkew = TimeSpan.Zero })?.Code == RejectCodes.AuthExpired, "older than max age");

        // "alg": "none" and key confusion (HS256 "signed" with the public key's text) are refused.
        string Unsigned(string alg, byte[]? hmacKey)
        {
            string head = Base64Url.Encode(Encoding.UTF8.GetBytes($"{{\"alg\":\"{alg}\",\"typ\":\"JWT\"}}"));
            string body = Base64Url.Encode(Encoding.UTF8.GetBytes(Claims("1", iss: "https://iss").ToJsonString()));
            string sig = hmacKey is null ? "" : Base64Url.Encode(HMACSHA256.HashData(hmacKey, Encoding.ASCII.GetBytes(head + "." + body)));
            return head + "." + body + "." + sig;
        }
        Check(JwtValidator.Check(Jwt.Parse(Unsigned("none", null)), [ecKey], rules) is { }, "alg none");
        byte[] pemBytes = Encoding.UTF8.GetBytes(ec.ExportSubjectPublicKeyInfoPem());
        Check(JwtValidator.Check(Jwt.Parse(Unsigned("HS256", pemBytes)), [ecKey], rules) is { }, "HS256 with a public key (key confusion)");
        Check(JwtValidator.Check(Jwt.Parse(Unsigned("HS256", Encoding.UTF8.GetBytes("s3cret"))), [JwtKey.FromSecret("s3cret")],
                                 new JwtRules { Algorithms = ["HS256"], Audiences = ["my-game"] }) is null, "HS256 with its secret, when allowed");

        var jwk = ecKey.ToJwk();
        jwk["kid"] = "k9";
        var fromJwk = JwtKey.FromJwks(new JsonObject { ["keys"] = new JsonArray(jwk, rsaKey.ToJwk(), new JsonObject { ["kty"] = "OKP" }) });
        Check(fromJwk.Count == 2 && JwtValidator.Check(es, fromJwk, rules) is null, "keys from a JWKS (unsupported kinds skipped)");
        try
        {
            Jwt.Parse("not.a");
            Check(false, "garbage is not a JWT");
        }
        catch (AuthException ex) { Check(ex.Code == RejectCodes.AuthFailed, "garbage is not a JWT"); }
    }

    private static async Task AuthTicketProvider(string root)
    {
        var (privatePem, publicPem) = TicketProvider.GenerateKeys();
        using var key = ECDsa.Create();
        key.ImportFromPem(privatePem);
        string Ticket(string sub, string jti, int lifetime = 300, string aud = "my-game") => Jwt.Sign(Claims(sub, lifetime, aud, jti), key, "k1");

        var provider = new TicketProvider();
        var settings = new JsonObject { ["publicKey"] = publicPem };
        var replay = new ReplayCache();
        var ok = VerifyWith(provider, Ticket("3f2a", "j1"), settings, replay);
        Check(ok.Accepted && ok.Account!.AccountId == "me:3f2a" && ok.Account.DisplayName == "Ala" && ok.Account.Provider == "ticket", "a ticket");
        Check(VerifyWith(provider, Ticket("3f2a", "j1"), settings, replay).Code == RejectCodes.AuthExpired, "a ticket works once (jti)");
        Check(VerifyWith(provider, Ticket("3f2a", "j2", aud: "other-game"), settings).Code == RejectCodes.AuthFailed, "a ticket of another game");
        Check(VerifyWith(provider, Ticket("3f2a", "j3", lifetime: 4000), settings, replay).Accepted, "a long one inside max age");
        var old = Claims("3f2a", 4000, jti: "j4");
        old["iat"] = AuthClock.Now.ToUnixTimeSeconds() - 3600;
        Check(VerifyWith(provider, Jwt.Sign(old, key), settings).Code == RejectCodes.AuthExpired, "too old (max age 10 min)");
        var unverified = Claims("3f2a", jti: "j5");
        unverified["email_verified"] = false;
        Check(VerifyWith(provider, Jwt.Sign(unverified, key), settings)?.Account?.Claim("email_verified") == "false", "unverified email: the claim says so");
        Check(VerifyWith(provider, Jwt.Sign(Claims("3f2a", jti: "j6"), key), new JsonObject { ["publicKey"] = publicPem, ["unverifiedEmail"] = "deny" }).Accepted,
              "deny unverified: a verified (default) ticket passes");
        var deny = Claims("3f2a", jti: "j7");
        deny["email_verified"] = false;
        Check(VerifyWith(provider, Jwt.Sign(deny, key), new JsonObject { ["publicKey"] = publicPem, ["unverifiedEmail"] = "deny" }).Code == RejectCodes.Rejected,
              "deny unverified");
        try
        {
            VerifyWith(provider, Ticket("x", "j8"), new JsonObject());
            Check(false, "no key: not configured");
        }
        catch (AuthException ex) { Check(ex.Code == RejectCodes.AuthNotConfigured, "no key: not configured"); }

        // The client against a fake account service: login, silent refresh (rotation), revoked refresh, logout.
        int refreshes = 0;
        using var service = new TestHttpServer(r => (r.Method, r.Path) switch
        {
            ("POST", "/api/login") when (string?)r.Json?["password"] == "good" => TestHttpServer.Json(new JsonObject
            {
                ["refreshToken"] = "r1", ["ticket"] = Ticket("3f2a", "login"), ["account"] = new JsonObject { ["name"] = "Ala" },
            }),
            ("POST", "/api/login") => TestHttpServer.Json(new JsonObject { ["error"] = "invalid_credentials", ["message"] = "wrong email or password" }, 401),
            ("POST", "/api/refresh") when (string?)r.Json?["refreshToken"] == $"r{refreshes + 1}" => TestHttpServer.Json(new JsonObject
            {
                ["refreshToken"] = $"r{++refreshes + 1}", ["ticket"] = Ticket("3f2a", $"refresh{refreshes}"),
            }),
            ("POST", "/api/refresh") => TestHttpServer.Json(new JsonObject { ["error"] = "invalid_refresh_token" }, 401),
            ("POST", "/api/logout") => TestHttpServer.Json(new JsonObject { ["ok"] = true }),
            _ => (404, "{}"),
        });
        var store = new SecureStore(Path.Combine(root, "ticket-client")).For("ticket");
        var client = new JsonObject { ["serviceUrl"] = service.Url };
        Check(await provider.AcquireAsync(Acquire(provider, client, store, false), default) is null, "nothing stored: the login screen");
        try
        {
            await provider.AcquireAsync(Acquire(provider, client, store, true, new() { ["email"] = "a@b.c", ["password"] = "bad" }), default);
            Check(false, "a wrong password fails");
        }
        catch (AuthException ex) { Check(ex.Code == "invalid_credentials" && ex.Message == "wrong email or password", "a wrong password fails"); }
        var login = await provider.AcquireAsync(Acquire(provider, client, store, true, new() { ["email"] = "a@b.c", ["password"] = "good" }), default);
        Check(login is { DisplayName: "Ala" } && VerifyWith(provider, Encoding.UTF8.GetString(login.Bytes), settings).Accepted, "login gives a ticket the server takes");
        Check(store.LoadText("refresh") == "r1", "the refresh token is kept");
        var silent = await provider.AcquireAsync(Acquire(provider, client, store, false), default);
        Check(silent is not null && store.LoadText("refresh") == "r2", "next start: refreshed silently, the refresh token rotated");
        store.SaveText("refresh", "revoked");
        Check(await provider.AcquireAsync(Acquire(provider, client, store, false), default) is null && store.LoadText("refresh") is null,
              "a revoked refresh token is forgotten");
        store.SaveText("refresh", "r3");
        await provider.SignOutAsync(Acquire(provider, client, store, false));
        Check(store.LoadText("refresh") is null && service.Requests.Any(r => r.Path == "/api/logout" && (string?)r.Json?["refreshToken"] == "r3"),
              "sign-out revokes the token at the service");
        try
        {
            await provider.AcquireAsync(Acquire(provider, new JsonObject { ["serviceUrl"] = "http://accounts.example.com" }, store, true,
                                                new() { ["email"] = "a", ["password"] = "b" }), default);
            Check(false, "http to another machine is refused");
        }
        catch (AuthException ex) { Check(ex.Code == RejectCodes.AuthNotConfigured, "http to another machine is refused"); }
    }

    private static async Task AuthOidcProvider(string root)
    {
        using var k1 = RSA.Create(2048);
        using var k2 = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        var jwk1 = JwtKey.FromPem(k1.ExportSubjectPublicKeyInfoPem(), "k1").ToJwk();
        var jwk2 = JwtKey.FromPem(k2.ExportSubjectPublicKeyInfoPem(), "k2").ToJwk();
        bool rotated = false, down = false;
        string? challenge = null;
        TestHttpServer? idp = null;
        idp = new TestHttpServer(r => r.Path switch
        {
            "/.well-known/openid-configuration" => TestHttpServer.Json(new JsonObject
            {
                ["issuer"] = idp!.Url, ["jwks_uri"] = idp.Url + "/jwks", ["authorization_endpoint"] = idp.Url + "/authorize",
                ["token_endpoint"] = idp.Url + "/token", ["device_authorization_endpoint"] = idp.Url + "/device",
            }),
            "/jwks" => TestHttpServer.Json(new JsonObject { ["keys"] = rotated ? new JsonArray(jwk2.DeepClone()) : new JsonArray(jwk1.DeepClone()) }),
            "/token" when r.Form.GetValueOrDefault("grant_type") == "authorization_code" =>
                Base64Url.Encode(SHA256.HashData(Encoding.ASCII.GetBytes(r.Form["code_verifier"]))) == challenge && r.Form["code"] == "c0de"
                    ? TestHttpServer.Json(new JsonObject { ["id_token"] = IdToken("u-7", k1, "k1", idp!.Url), ["refresh_token"] = "rt" })
                    : TestHttpServer.Json(new JsonObject { ["error"] = "invalid_grant" }, 400),
            "/token" when down => (503, "{}"),
            "/token" when r.Form.GetValueOrDefault("grant_type") == "refresh_token" && r.Form["refresh_token"] == "rt" =>
                TestHttpServer.Json(new JsonObject { ["id_token"] = IdToken("u-7", k1, "k1", idp!.Url), ["refresh_token"] = "rt" }),
            "/device" => TestHttpServer.Json(new JsonObject { ["device_code"] = "dev", ["user_code"] = "ABCD-1234", ["verification_uri"] = idp!.Url + "/activate", ["interval"] = 0.05, ["expires_in"] = 60 }),
            "/token" when r.Form.GetValueOrDefault("grant_type")?.EndsWith("device_code") == true =>
                idp!.Requests.Count(x => x.Path == "/token") < 3
                    ? TestHttpServer.Json(new JsonObject { ["error"] = "authorization_pending" }, 400)
                    : TestHttpServer.Json(new JsonObject { ["id_token"] = IdToken("u-8", k1, "k1", idp.Url) }),
            _ => (404, "{}"),
        });
        using var _ = idp;
        static string IdToken(string sub, AsymmetricAlgorithm key, string kid, string issuer)
        {
            var c = Claims(sub, aud: "client-1", iss: issuer);
            c["email"] = "ala@example.com";
            c["email_verified"] = true;
            c["user_metadata"] = new JsonObject { ["name"] = "Ala M." };
            return Jwt.Sign(c, key, kid);
        }

        JwksCache.Shared.Clear();
        OidcDiscovery.Clear();
        var provider = new OidcProvider();
        var settings = new JsonObject { ["issuer"] = idp.Url, ["audience"] = "client-1", ["clientId"] = "client-1" };
        var ok = VerifyWith(provider, IdToken("u-1", k1, "k1", idp.Url), settings);
        Check(ok.Accepted && ok.Account!.AccountId == $"oidc:{idp.Url}|u-1" && ok.Account.DisplayName == "Ala"
              && ok.Account.Claim("email") == "ala@example.com" && ok.Account.Claim("email_verified") == "true", "an id token (discovery, JWKS)");
        int fetches = JwksCache.Shared.Fetches;
        VerifyWith(provider, IdToken("u-1", k1, "k1", idp.Url), settings);
        Check(JwksCache.Shared.Fetches == fetches, "the keys are cached");
        Check(VerifyWith(provider, IdToken("u-1", k1, "k1", "https://evil"), settings).Code == RejectCodes.AuthFailed, "another issuer");

        // The service rotates its keys: a token with the new kid makes the cache fetch again.
        rotated = true;
        Check(!VerifyWith(provider, IdToken("u-2", k2, "k2", idp.Url), settings).Accepted, "a new key right after a fetch: not fetched again yet");
        JwksCache.Shared.MinRefetch = TimeSpan.Zero;
        try
        {
            Check(VerifyWith(provider, IdToken("u-2", k2, "k2", idp.Url), settings).Accepted, "rotation: the new key is fetched");
            rotated = false;  // ...and back, for the rest of the test
            Check(VerifyWith(provider, IdToken("u-2", k1, "k1", idp.Url), settings).Accepted, "rotation back");
        }
        finally { JwksCache.Shared.MinRefetch = TimeSpan.FromSeconds(30); }

        var custom = new JsonObject
        {
            ["issuer"] = idp.Url, ["audience"] = "client-1", ["idPrefix"] = "studio:", ["nameClaims"] = new JsonArray("user_metadata.name"),
            ["copyClaims"] = new JsonArray("email"), ["algorithms"] = new JsonArray("RS256"),
        };
        var mapped = VerifyWith(provider, IdToken("u-3", k1, "k1", idp.Url), custom);
        Check(mapped.Account is { AccountId: "studio:u-3", DisplayName: "Ala M." } && mapped.Account.Claim("email_verified") is null, "prefix, nested name, copied claims");
        Check(VerifyWith(provider, IdToken("u-3", k2, "k2", idp.Url), new JsonObject(custom.Select(p => KeyValuePair.Create(p.Key, p.Value?.DeepClone())))
                         { ["algorithms"] = new JsonArray("RS256") }).Code == RejectCodes.AuthFailed, "an algorithm that is not allowed");

        // Presets.
        var supabase = OidcPresets.Resolve(new ProviderSettings(new JsonObject { ["preset"] = "supabase", ["project"] = "abc", ["apiKey"] = "anon" }));
        Check(supabase.Text("issuer") == "https://abc.supabase.co/auth/v1" && supabase.Text("audience") == "authenticated" && supabase.Text("apiKey") == "anon", "the supabase preset");
        try
        {
            OidcPresets.Resolve(new ProviderSettings(new JsonObject { ["preset"] = "firebase" }));
            Check(false, "a preset names what it needs");
        }
        catch (AuthException ex) { Check(ex.Message.Contains("\"project\""), "a preset names what it needs"); }
        var legacy = new JsonObject { ["issuer"] = "https://abc.supabase.co/auth/v1", ["audience"] = "authenticated", ["jwtSecret"] = "super-secret" };
        var hsClaims = Claims("u-9", aud: "authenticated", iss: "https://abc.supabase.co/auth/v1");
        string head = Base64Url.Encode(Encoding.UTF8.GetBytes("{\"alg\":\"HS256\",\"typ\":\"JWT\"}")), body = Base64Url.Encode(Encoding.UTF8.GetBytes(hsClaims.ToJsonString()));
        string hs = head + "." + body + "." + Base64Url.Encode(HMACSHA256.HashData(Encoding.UTF8.GetBytes("super-secret"), Encoding.ASCII.GetBytes(head + "." + body)));
        Check(VerifyWith(provider, hs, legacy).Accepted, "a service that signs with a secret (jwtSecret, server only)");
        Check(provider.ServerOnlySettings.Contains("jwtSecret"), "the secret is left out of client builds");

        // The client: the system browser (PKCE, loopback redirect), the refresh token next time, a device code.
        var store = new SecureStore(Path.Combine(root, "oidc-client")).For("oidc");
        OidcProvider.OpenBrowser = async uri =>
        {
            var query = uri.Query.TrimStart('?').Split('&').Select(p => p.Split('=', 2)).ToDictionary(p => p[0], p => Uri.UnescapeDataString(p[1]));
            challenge = query["code_challenge"];
            Check(query["code_challenge_method"] == "S256" && query["client_id"] == "client-1", "PKCE parameters");
            using var ahead = new System.Net.Sockets.TcpClient();  // browsers open connections in advance and send nothing on them
            await ahead.ConnectAsync("127.0.0.1", new Uri(query["redirect_uri"]).Port);
            using var http = new HttpClient();
            await http.GetAsync($"{query["redirect_uri"]}?code=c0de&state={Uri.EscapeDataString(query["state"])}");
        };
        var browser = await provider.AcquireAsync(Acquire(provider, settings, store, true), default);
        Check(browser is not null && VerifyWith(provider, Encoding.UTF8.GetString(browser.Bytes), settings).Account?.AccountId.EndsWith("|u-7") == true,
              "signed in in the browser");
        Check(store.LoadText("refresh") == "rt", "the refresh token is kept");
        Check(await provider.AcquireAsync(Acquire(provider, settings, store, false), default) is not null, "next start: silently");
        down = true;
        try
        {
            await provider.AcquireAsync(Acquire(provider, settings, store, false), default);
            Check(false, "a service that is down signs nobody in");
        }
        catch (AuthException ex) { Check(ex.Code == RejectCodes.AuthUnavailable && store.LoadText("refresh") == "rt", "a service that is down: the stored sign-in stays"); }
        down = false;
        await provider.SignOutAsync(Acquire(provider, settings, store, false));
        Check(await provider.AcquireAsync(Acquire(provider, settings, store, false), default) is null, "after signing out: the login screen");
        Check(await provider.AcquireAsync(Acquire(provider, settings, store, false, new() { ["token"] = "from-sdk" }), default) is { } passed
              && Encoding.UTF8.GetString(passed.Bytes) == "from-sdk", "a token from the service's SDK is passed through");

        AuthPrompt? shown = null;
        var device = new JsonObject(settings.Select(p => KeyValuePair.Create(p.Key, p.Value?.DeepClone()))) { ["flow"] = "device" };
        var byDevice = await provider.AcquireAsync(Acquire(provider, device, store, true, prompt: p => shown ??= p), default);
        Check(shown is { UserCode: "ABCD-1234" } && byDevice is not null, "device code: the code is shown, then the token comes");
        OidcProvider.OpenBrowser = _ => Task.CompletedTask;
    }

    private static async Task AuthWebhookProvider()
    {
        int calls = 0;
        using var backend = new TestHttpServer(r =>
        {
            calls++;
            if (r.Headers.GetValueOrDefault("authorization") != "Bearer hook-secret") return TestHttpServer.Json(new JsonObject { ["ok"] = false, ["reason"] = "who are you" }, 403);
            string token = (string?)r.Json?["token"] ?? "";
            return token switch
            {
                "flaky" when calls == 1 => (503, "{}"),
                "good" or "flaky" => TestHttpServer.Json(new JsonObject { ["ok"] = true, ["accountId"] = "42", ["displayName"] = "Ala", ["claims"] = new JsonObject { ["tier"] = "gold" } }),
                "banned" => TestHttpServer.Json(new JsonObject { ["ok"] = false, ["code"] = "banned", ["reason"] = "cheating" }),
                _ => TestHttpServer.Json(new JsonObject { ["ok"] = false }),
            };
        });
        var provider = new WebhookProvider();
        WebhookProvider.ClearCache();
        var settings = new JsonObject { ["url"] = backend.Url + "/verify", ["secret"] = "hook-secret" };
        var ok = VerifyWith(provider, "good", settings);
        Check(ok.Account is { AccountId: "webhook:42", DisplayName: "Ala" } && ok.Account.Claim("tier") == "gold", "the backend's account");
        var request = backend.Requests.Last();
        Check((string?)request.Json?["gameId"] == "my-game" && (int?)request.Json?["player"] == 1, "the request names the game and the player");
        var banned = VerifyWith(provider, "banned", settings);
        Check(banned.Code == "banned" && banned.Reason == "cheating", "the backend's refusal and code");
        Check(VerifyWith(provider, "nope", settings).Code == RejectCodes.AuthFailed, "a refusal without a code");
        Check(VerifyWith(provider, "good", new JsonObject { ["url"] = backend.Url, ["secret"] = "wrong" }).Code == RejectCodes.AuthFailed, "the secret is checked");
        calls = 0;
        Check(VerifyWith(provider, "flaky", settings).Accepted && calls == 2, "a 5xx is retried");
        var cached = new JsonObject { ["url"] = backend.Url, ["secret"] = "hook-secret", ["cacheSeconds"] = 60, ["idPrefix"] = "" };
        calls = 0;
        VerifyWith(provider, "good", cached);
        var again = VerifyWith(provider, "good", cached);
        Check(calls == 1 && again.Account!.AccountId == "42", "a cached answer; idPrefix \"\" keeps the id");
        Check(provider.ServerOnlySettings.Contains("secret"), "the secret stays on the server");
        Check(await provider.AcquireAsync(Acquire(provider, new JsonObject(), new SecureStore(Path.GetTempPath()), false), default) is null,
              "the client needs a token from the game");

        using var playfab = new TestHttpServer(r => r.Headers.GetValueOrDefault("x-secretkey") == "pf-secret" && (string?)r.Json?["SessionTicket"] == "pf-ticket"
            ? TestHttpServer.Json(JsonNode.Parse("""{"code":200,"data":{"UserInfo":{"PlayFabId":"A1B2","TitleInfo":{"DisplayName":"Ola"}},"IsSessionTicketExpired":false}}""")!)
            : TestHttpServer.Json(JsonNode.Parse("""{"code":401,"errorMessage":"Invalid session ticket"}""")!, 401));
        var pf = new JsonObject { ["mode"] = "playfab", ["titleId"] = "T1", ["secretKey"] = "pf-secret", ["url"] = playfab.Url + "/Server/AuthenticateSessionTicket" };
        Check(VerifyWith(provider, "pf-ticket", pf).Account is { AccountId: "playfab:A1B2", DisplayName: "Ola" }, "PlayFab session tickets");
        Check(VerifyWith(provider, "stolen", pf).Reason == "Invalid session ticket", "PlayFab refuses");
    }
}
