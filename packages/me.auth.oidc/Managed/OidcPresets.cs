using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace MultiEngine.Authentication;

/// <summary>
/// Ready settings of popular services for the "oidc" provider. A preset is a starting point: the
/// project's settings override any of its values, and <c>{name}</c> in a preset's text is the setting
/// <c>name</c> (e.g. "supabase" needs "project"). Check the values against the service's own
/// documentation when you set it up: services change their URLs from time to time.
/// </summary>
public static class OidcPresets
{
    private static readonly Regex s_placeholder = new(@"\{([A-Za-z][A-Za-z0-9]*)\}", RegexOptions.Compiled);

    /// <summary>The presets by name.</summary>
    public static IReadOnlyDictionary<string, string> All { get; } = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
    {
        // Supabase: settings "project" (the ref in https://<ref>.supabase.co) and "apiKey" (the anon key, public).
        // Projects with asymmetric JWT keys use the JWKS; older ones sign with a secret: set "jwtSecret" (server only).
        ["supabase"] = """
            { "issuer": "https://{project}.supabase.co/auth/v1", "audience": "authenticated",
              "jwksUri": "https://{project}.supabase.co/auth/v1/.well-known/jwks.json",
              "idPrefix": "supabase:", "nameClaims": ["user_metadata.name", "user_metadata.full_name", "email"],
              "password": "supabase", "url": "https://{project}.supabase.co", "tokenType": "access_token" }
            """,
        // Firebase Authentication: settings "project" (the project id) and "apiKey" (the web API key, public).
        ["firebase"] = """
            { "issuer": "https://securetoken.google.com/{project}", "audience": "{project}",
              "jwksUri": "https://www.googleapis.com/service_accounts/v1/jwk/securetoken@system.gserviceaccount.com",
              "algorithms": ["RS256"], "idPrefix": "firebase:", "nameClaims": ["name", "email"], "password": "firebase" }
            """,
        // Auth0: settings "domain" (tenant.eu.auth0.com or a custom domain), "clientId", "audience" (the client id for id tokens, or an API identifier).
        ["auth0"] = """
            { "issuer": "https://{domain}/", "idPrefix": "auth0:", "nameClaims": ["name", "nickname", "email"] }
            """,
        // Keycloak: settings "host" (keycloak.example.com) and "realm", "clientId", "audience".
        ["keycloak"] = """
            { "issuer": "https://{host}/realms/{realm}", "idPrefix": "keycloak:", "nameClaims": ["preferred_username", "name", "email"] }
            """,
        // Amazon Cognito: settings "region", "userPool", "clientId"; id tokens carry the client id in "aud",
        // access tokens in "client_id" (set "audienceClaim": "client_id" and "tokenType": "access_token").
        ["cognito"] = """
            { "issuer": "https://cognito-idp.{region}.amazonaws.com/{userPool}",
              "jwksUri": "https://cognito-idp.{region}.amazonaws.com/{userPool}/.well-known/jwks.json",
              "audience": "{clientId}", "idPrefix": "cognito:", "nameClaims": ["cognito:username", "email"] }
            """,
        // Epic Online Services, Connect interface: the ID token of a product user (EOS_Connect_CopyIdToken); setting "clientId".
        // The issuer is not checked (set "issuer" to what your tokens carry to check it); the keys are Epic's.
        ["eos"] = """
            { "jwksUri": "https://api.epicgames.dev/auth/v1/oauth/jwks", "audience": "{clientId}", "algorithms": ["RS256"],
              "idPrefix": "eos:", "nameClaims": ["pfdn", "name"] }
            """,
        // Google accounts (Sign in with Google): setting "clientId".
        ["google"] = """
            { "issuers": ["https://accounts.google.com", "accounts.google.com"], "audience": "{clientId}",
              "jwksUri": "https://www.googleapis.com/oauth2/v3/certs", "idPrefix": "google:", "nameClaims": ["name", "email"],
              "authorizationEndpoint": "https://accounts.google.com/o/oauth2/v2/auth", "tokenEndpoint": "https://oauth2.googleapis.com/token",
              "deviceAuthorizationEndpoint": "https://oauth2.googleapis.com/device/code" }
            """,
        // Sign in with Apple: setting "clientId" (the services id / bundle id).
        ["apple"] = """
            { "issuer": "https://appleid.apple.com", "audience": "{clientId}", "jwksUri": "https://appleid.apple.com/auth/keys",
              "idPrefix": "apple:", "nameClaims": ["email"], "algorithms": ["RS256"] }
            """,
    };

    /// <summary>The settings with their preset under them and {name} filled in from the settings.</summary>
    /// <param name="settings">The project's oidc settings (may name a "preset").</param>
    public static ProviderSettings Resolve(ProviderSettings settings)
    {
        if (settings.Text("preset") is not { } name) return settings;
        if (!All.TryGetValue(name, out var json))
            throw new AuthException(RejectCodes.AuthNotConfigured, $"Project Settings → Auth → oidc: no preset \"{name}\" ({string.Join(", ", All.Keys)})");
        var merged = (JsonNode.Parse(json) as JsonObject)!;
        foreach (var (key, value) in settings.Json) merged[key] = value?.DeepClone();
        foreach (var key in merged.Select(p => p.Key).ToList()) merged[key] = Fill(merged[key], settings);
        return new ProviderSettings(merged);
    }

    private static JsonNode? Fill(JsonNode? node, ProviderSettings settings) => node switch
    {
        JsonValue v when v.TryGetValue(out string? s) => JsonValue.Create(s_placeholder.Replace(s, m =>
            settings.Text(m.Groups[1].Value) ?? throw new AuthException(RejectCodes.AuthNotConfigured,
                $"Project Settings → Auth → oidc: the preset needs the setting \"{m.Groups[1].Value}\""))),
        JsonArray a => new JsonArray(a.Select(n => Fill(n?.DeepClone(), settings)).ToArray()),
        _ => node?.DeepClone(),
    };
}
