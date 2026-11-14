using System.Globalization;
using System.Net.Http.Json;
using System.Text.Json.Nodes;

namespace MultiEngine.Authentication;

/// <summary>
/// The account service's actions that are not signing in, for the game's own screens: creating an
/// account, a forgotten password, sending the confirmation again. They go to Project Settings → Auth →
/// ticket → serviceUrl (templates/services/AccountService). The emails are in the player's language
/// (Polish or English, by the system's language). Signing in is <see cref="MultiEngine.Auth.LoginWithPasswordAsync"/>.
/// </summary>
/// <example>
/// <code>
/// var result = await TicketAccounts.RegisterAsync(email, password, name);
/// status.Text = result.Succeeded ? "Check your email: we sent you a link." : result.Error!.Text;
/// </code>
/// </example>
public static class TicketAccounts
{
    /// <summary>Creates an account; the service mails a confirmation link. The answer is the same whether the email had an account or not.</summary>
    /// <param name="email">The email.</param>
    /// <param name="password">The password (at least the service's minimum length).</param>
    /// <param name="name">The name in the game (empty: the email's part before @).</param>
    /// <param name="cancel">Stops waiting.</param>
    public static Task<LoginResult> RegisterAsync(string email, string password, string name, CancellationToken cancel = default) =>
        PostAsync("/api/register", new JsonObject { ["email"] = email, ["password"] = password, ["name"] = name }, cancel);

    /// <summary>Mails a link to set a new password (the same answer for any email).</summary>
    /// <param name="email">The email.</param>
    /// <param name="cancel">Stops waiting.</param>
    public static Task<LoginResult> ForgotPasswordAsync(string email, CancellationToken cancel = default) =>
        PostAsync("/api/password/forgot", new JsonObject { ["email"] = email }, cancel);

    /// <summary>Mails the confirmation link again.</summary>
    /// <param name="email">The email.</param>
    /// <param name="cancel">Stops waiting.</param>
    public static Task<LoginResult> ResendConfirmationAsync(string email, CancellationToken cancel = default) =>
        PostAsync("/api/confirm/resend", new JsonObject { ["email"] = email }, cancel);

    private static async Task<LoginResult> PostAsync(string path, JsonObject body, CancellationToken cancel)
    {
        try
        {
            string service = Auth.Settings(TicketProvider.ProviderId).Require("serviceUrl").TrimEnd('/');
            body["lang"] = CultureInfo.CurrentUICulture.TwoLetterISOLanguageName;
            using var response = await AuthHttp.Client.PostAsync(AuthHttp.RequireHttps(service + path, "serviceUrl"), AuthHttp.Json(body), cancel);
            if (response.IsSuccessStatusCode) return new LoginResult(true, null, null);
            JsonObject? answer = null;
            try { answer = await response.Content.ReadFromJsonAsync<JsonObject>(cancel); }
            catch (System.Text.Json.JsonException) { }
            return new LoginResult(false, null, new AuthError((string?)answer?["error"] ?? RejectCodes.AuthUnavailable,
                                                              (string?)answer?["message"] ?? $"the account service answered {(int)response.StatusCode}"));
        }
        catch (AuthException ex) { return new LoginResult(false, null, new AuthError(ex.Code, ex.Message)); }
        catch (HttpRequestException ex) { return new LoginResult(false, null, new AuthError(RejectCodes.AuthUnavailable, ex.Message)); }
    }
}
