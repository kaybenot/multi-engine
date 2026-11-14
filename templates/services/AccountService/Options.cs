using System.Text.RegularExpressions;

namespace AccountService;

/// <summary>
/// The "Accounts" section of appsettings.json. Any text may hold ${NAME}: the environment variable
/// NAME (keys, passwords, API keys never go into files). The usual ASP.NET overrides work too
/// (environment variable Accounts__Mail__ApiKey, command line --Accounts:PublicUrl=...).
/// </summary>
public sealed class AccountOptions
{
    /// <summary>Where the service is reachable from outside: the tickets' issuer and the links in emails.</summary>
    public string PublicUrl { get; set; } = "http://localhost:5080";
    /// <summary>Where the example web pages are (links in emails point there); default PublicUrl.</summary>
    public string? WebsiteUrl { get; set; }
    /// <summary>The games tickets may be issued for (their "gameId" in Project Settings → Auth). At least one.</summary>
    public List<string> GameIds { get; set; } = new();
    public DatabaseOptions Database { get; set; } = new();
    /// <summary>The ES256 private key (PEM text); or a file with it (SigningKeyFile). Development makes one in keys/.</summary>
    public string? SigningKey { get; set; }
    public string SigningKeyFile { get; set; } = "keys/signing.pem";
    public int TicketLifetimeSeconds { get; set; } = 300;
    public int AccessTokenMinutes { get; set; } = 15;
    public int RefreshLifetimeDays { get; set; } = 60;
    public int ConfirmTokenHours { get; set; } = 48;
    public int ResetTokenMinutes { get; set; } = 60;
    /// <summary>False: accounts that have not confirmed their email can play (their tickets say email_verified=false; the game decides). True: they cannot sign in.</summary>
    public bool RequireConfirmedEmail { get; set; }
    public int MinPasswordLength { get; set; } = 10;
    public int LockAfterFailures { get; set; } = 5;
    public int LockMinutes { get; set; } = 15;
    public int RequestsPerMinutePerAddress { get; set; } = 30;
    /// <summary>Origins of your website that may call the API from a browser.</summary>
    public List<string> CorsOrigins { get; set; } = new();
    /// <summary>Behind a reverse proxy that terminates TLS: trust its X-Forwarded-For / X-Forwarded-Proto.</summary>
    public bool BehindProxy { get; set; }
    /// <summary>Serve the example pages of wwwroot/.</summary>
    public bool ServeExamplePages { get; set; } = true;
    public MailOptions Mail { get; set; } = new();

    public string Website => (WebsiteUrl ?? PublicUrl).TrimEnd('/');

    /// <summary>Replaces ${NAME} in every text with the environment variable NAME.</summary>
    public void ExpandEnvironment()
    {
        SigningKey = Expand(SigningKey);
        Database.Connection = Expand(Database.Connection) ?? "";
        Mail.ApiKey = Expand(Mail.ApiKey);
        Mail.Domain = Expand(Mail.Domain);
        Mail.Smtp.Password = Expand(Mail.Smtp.Password);
        Mail.Smtp.User = Expand(Mail.Smtp.User);
        PublicUrl = Expand(PublicUrl) ?? PublicUrl;
    }

    private static readonly Regex s_variable = new(@"\$\{([A-Za-z_][A-Za-z0-9_]*)\}");

    public static string? Expand(string? text) =>
        text is null ? null : s_variable.Replace(text, m => Environment.GetEnvironmentVariable(m.Groups[1].Value) ?? "");
}

public sealed class DatabaseOptions
{
    /// <summary>sqlite, postgres or mysql.</summary>
    public string Provider { get; set; } = "sqlite";
    public string Connection { get; set; } = "Data Source=accounts.db";
}

public sealed class MailOptions
{
    /// <summary>file (development: mails go to Folder and the console), smtp, postmark, resend, mailgun, brevo.</summary>
    public string Sender { get; set; } = "file";
    public string From { get; set; } = "Game <no-reply@example.com>";
    public string Folder { get; set; } = "mail-outbox";
    public string? ApiKey { get; set; }
    /// <summary>Mailgun: the sending domain; Mailgun EU: set ApiUrl to https://api.eu.mailgun.net.</summary>
    public string? Domain { get; set; }
    public string? ApiUrl { get; set; }
    public SmtpOptions Smtp { get; set; } = new();
    /// <summary>Languages of the templates (Templates/&lt;lang&gt;/); the first is the default.</summary>
    public List<string> Languages { get; set; } = new() { "en", "pl" };
    /// <summary>The game's name in the emails.</summary>
    public string GameName { get; set; } = "Game";
}

public sealed class SmtpOptions
{
    public string Host { get; set; } = "";
    public int Port { get; set; } = 587;
    public bool StartTls { get; set; } = true;
    public string? User { get; set; }
    public string? Password { get; set; }
}
