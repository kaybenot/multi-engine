using System.Net;
using System.Net.Http.Headers;
using System.Net.Mail;
using System.Text;
using System.Text.Json.Nodes;

namespace AccountService.Mail;

public sealed record MailMessage(string To, string Subject, string Text);

/// <summary>Sends the service's emails. Implementations: file (development), SMTP, and the HTTP APIs of Postmark, Resend, Mailgun and Brevo; Amazon SES works through its SMTP interface.</summary>
public interface IMailSender
{
    Task SendAsync(MailMessage message, CancellationToken cancel);
}

public static class MailSenders
{
    public static IMailSender Create(MailOptions o, HttpClient http, ILogger log) => o.Sender.Trim().ToLowerInvariant() switch
    {
        "file" => new FileSender(o.Folder, log),
        "smtp" => new SmtpSender(o),
        "postmark" => new PostmarkSender(o, http),
        "resend" => new ResendSender(o, http),
        "mailgun" => new MailgunSender(o, http),
        "brevo" => new BrevoSender(o, http),
        var other => throw new InvalidOperationException($"Accounts:Mail:Sender: file, smtp, postmark, resend, mailgun or brevo (not {other})"),
    };

    internal static string Require(string? value, string name) =>
        string.IsNullOrWhiteSpace(value) ? throw new InvalidOperationException($"Accounts:Mail:{name} is not set") : value;

    internal static async Task Check(HttpResponseMessage response, string service)
    {
        if (response.IsSuccessStatusCode) return;
        string body = await response.Content.ReadAsStringAsync();
        throw new InvalidOperationException($"{service} refused the email ({(int)response.StatusCode}): {body}");
    }

    /// <summary>"Game &lt;no-reply@example.com&gt;" → ("Game", "no-reply@example.com").</summary>
    internal static (string Name, string Address) Split(string from)
    {
        var address = new MailAddress(from);
        return (address.DisplayName, address.Address);
    }
}

/// <summary>Development: every email is a file in a folder (and a line in the log with its link).</summary>
public sealed class FileSender(string folder, ILogger log) : IMailSender
{
    public async Task SendAsync(MailMessage m, CancellationToken cancel)
    {
        Directory.CreateDirectory(folder);
        string file = Path.Combine(folder, $"{DateTime.UtcNow:yyyyMMdd-HHmmss-fff}-{Guid.NewGuid().ToString("N")[..6]}.txt");
        await File.WriteAllTextAsync(file, $"To: {m.To}\nSubject: {m.Subject}\n\n{m.Text}", cancel);
        log.LogInformation("mail to {To}: {Subject} ({File})", m.To, m.Subject, file);
    }
}

public sealed class SmtpSender(MailOptions o) : IMailSender
{
    public async Task SendAsync(MailMessage m, CancellationToken cancel)
    {
        using var client = new SmtpClient(MailSenders.Require(o.Smtp.Host, "Smtp:Host"), o.Smtp.Port) { EnableSsl = o.Smtp.StartTls };
        if (!string.IsNullOrEmpty(o.Smtp.User)) client.Credentials = new NetworkCredential(o.Smtp.User, o.Smtp.Password);
        using var mail = new System.Net.Mail.MailMessage(o.From, m.To, m.Subject, m.Text) { BodyEncoding = Encoding.UTF8, SubjectEncoding = Encoding.UTF8 };
        await client.SendMailAsync(mail, cancel);
    }
}

public sealed class PostmarkSender(MailOptions o, HttpClient http) : IMailSender
{
    public async Task SendAsync(MailMessage m, CancellationToken cancel)
    {
        using var request = new HttpRequestMessage(HttpMethod.Post, (o.ApiUrl ?? "https://api.postmarkapp.com") + "/email")
        {
            Content = Json(new JsonObject { ["From"] = o.From, ["To"] = m.To, ["Subject"] = m.Subject, ["TextBody"] = m.Text, ["MessageStream"] = "outbound" }),
        };
        request.Headers.Add("X-Postmark-Server-Token", MailSenders.Require(o.ApiKey, "ApiKey"));
        using var response = await http.SendAsync(request, cancel);
        await MailSenders.Check(response, "Postmark");
    }

    internal static StringContent Json(JsonNode n) => new(n.ToJsonString(), Encoding.UTF8, "application/json");
}

public sealed class ResendSender(MailOptions o, HttpClient http) : IMailSender
{
    public async Task SendAsync(MailMessage m, CancellationToken cancel)
    {
        using var request = new HttpRequestMessage(HttpMethod.Post, (o.ApiUrl ?? "https://api.resend.com") + "/emails")
        {
            Content = PostmarkSender.Json(new JsonObject { ["from"] = o.From, ["to"] = new JsonArray(m.To), ["subject"] = m.Subject, ["text"] = m.Text }),
        };
        request.Headers.Authorization = new AuthenticationHeaderValue("Bearer", MailSenders.Require(o.ApiKey, "ApiKey"));
        using var response = await http.SendAsync(request, cancel);
        await MailSenders.Check(response, "Resend");
    }
}

public sealed class MailgunSender(MailOptions o, HttpClient http) : IMailSender
{
    public async Task SendAsync(MailMessage m, CancellationToken cancel)
    {
        string domain = MailSenders.Require(o.Domain, "Domain");
        using var request = new HttpRequestMessage(HttpMethod.Post, $"{o.ApiUrl ?? "https://api.mailgun.net"}/v3/{domain}/messages")
        {
            Content = new FormUrlEncodedContent(new Dictionary<string, string> { ["from"] = o.From, ["to"] = m.To, ["subject"] = m.Subject, ["text"] = m.Text }),
        };
        request.Headers.Authorization = new AuthenticationHeaderValue("Basic",
            Convert.ToBase64String(Encoding.ASCII.GetBytes("api:" + MailSenders.Require(o.ApiKey, "ApiKey"))));
        using var response = await http.SendAsync(request, cancel);
        await MailSenders.Check(response, "Mailgun");
    }
}

public sealed class BrevoSender(MailOptions o, HttpClient http) : IMailSender
{
    public async Task SendAsync(MailMessage m, CancellationToken cancel)
    {
        var (name, address) = MailSenders.Split(o.From);
        using var request = new HttpRequestMessage(HttpMethod.Post, (o.ApiUrl ?? "https://api.brevo.com") + "/v3/smtp/email")
        {
            Content = PostmarkSender.Json(new JsonObject
            {
                ["sender"] = new JsonObject { ["name"] = name, ["email"] = address },
                ["to"] = new JsonArray(new JsonObject { ["email"] = m.To }),
                ["subject"] = m.Subject,
                ["textContent"] = m.Text,
            }),
        };
        request.Headers.Add("api-key", MailSenders.Require(o.ApiKey, "ApiKey"));
        using var response = await http.SendAsync(request, cancel);
        await MailSenders.Check(response, "Brevo");
    }
}

/// <summary>
/// The emails' texts: Templates/&lt;lang&gt;/&lt;name&gt;.txt, the first line "Subject: ...", then the text, with
/// {{name}}, {{game}}, {{link}}, {{email}} filled in. Edit them freely.
/// </summary>
public sealed class MailTemplates(MailOptions o, string folder)
{
    public MailMessage Render(string template, string language, string to, IReadOnlyDictionary<string, string> values)
    {
        string lang = o.Languages.Contains(language) ? language : o.Languages.FirstOrDefault() ?? "en";
        string file = Path.Combine(folder, lang, template + ".txt");
        if (!File.Exists(file)) file = Path.Combine(folder, "en", template + ".txt");
        string text = File.ReadAllText(file).Replace("\r\n", "\n");
        foreach (var (key, value) in values.Append(new("game", o.GameName))) text = text.Replace("{{" + key + "}}", value);
        int newline = text.IndexOf('\n');
        string subject = text[..newline].StartsWith("Subject:", StringComparison.Ordinal) ? text[8..newline].Trim() : o.GameName;
        return new MailMessage(to, subject, text[(newline + 1)..].TrimStart('\n'));
    }

    /// <summary>The language of a request: its "lang" field, else Accept-Language, else the first of Languages.</summary>
    public string LanguageOf(string? asked, string? acceptLanguage)
    {
        if (asked is { Length: >= 2 } && o.Languages.Contains(asked[..2].ToLowerInvariant())) return asked[..2].ToLowerInvariant();
        foreach (string part in (acceptLanguage ?? "").Split(','))
        {
            string tag = part.Split(';')[0].Trim();
            if (tag.Length >= 2 && o.Languages.Contains(tag[..2].ToLowerInvariant())) return tag[..2].ToLowerInvariant();
        }
        return o.Languages.FirstOrDefault() ?? "en";
    }
}
