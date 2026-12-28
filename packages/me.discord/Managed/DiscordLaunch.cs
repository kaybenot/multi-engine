using System.Diagnostics;
using System.Runtime.Versioning;
using Microsoft.Win32;

namespace MultiEngine.Discord;

/// <summary>
/// Tells the computer how Discord starts the game when it is not running (Join, an accepted invitation): Discord opens
/// <c>discord-&lt;application id&gt;://</c>, which belongs to the player's account on this computer, not to the whole system.
/// </summary>
internal static class DiscordLaunch
{
    /// <summary>What to start: the game, or its address on Steam when it is played from there.</summary>
    internal static string? SteamAddress(string executable, uint steamAppId) =>
        steamAppId != 0 && executable.Replace('\\', '/').Contains("/steamapps/", StringComparison.OrdinalIgnoreCase)
            ? $"steam://rungameid/{steamAppId}" : null;

    /// <summary>Registers this game; nothing happens where it cannot (macOS needs an app bundle). Writes only what changed.</summary>
    public static void Register(string applicationId, string gameName, uint steamAppId)
    {
        if (Environment.ProcessPath is not { } exe) return;
        try
        {
            if (OperatingSystem.IsWindows()) RegisterWindows(applicationId, exe, SteamAddress(exe, steamAppId));
            else if (OperatingSystem.IsLinux())
            {
                string data = Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } home
                    ? home : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "share");
                if (!WriteDesktopFile(Path.Combine(data, "applications"), applicationId, gameName, exe, SteamAddress(exe, steamAppId))) return;
                using var _ = Process.Start(new ProcessStartInfo("xdg-mime", ["default", FileName(applicationId), $"x-scheme-handler/discord-{applicationId}"])
                {
                    UseShellExecute = false, RedirectStandardError = true, RedirectStandardOutput = true,
                });
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Security.SecurityException or System.ComponentModel.Win32Exception)
        {
            Log.Info($"discord: Discord cannot start the game by itself ({ex.Message})");
        }
    }

    [SupportedOSPlatform("windows")]
    private static void RegisterWindows(string applicationId, string exe, string? steam)
    {
        using var key = Registry.CurrentUser.CreateSubKey($@"Software\Classes\discord-{applicationId}");
        string command = steam is null ? $"\"{exe}\"" : SteamCommand(steam) ?? $"\"{exe}\"";
        using var open = key.CreateSubKey(@"shell\open\command");
        if (open.GetValue("") as string == command) return;
        key.SetValue("", $"URL:Run game {applicationId} protocol");
        key.SetValue("URL Protocol", "");
        using (var icon = key.CreateSubKey("DefaultIcon")) icon.SetValue("", exe);
        open.SetValue("", command);
    }

    [SupportedOSPlatform("windows")]
    private static string? SteamCommand(string address)
    {
        using var steam = Registry.CurrentUser.OpenSubKey(@"Software\Valve\Steam");
        return steam?.GetValue("SteamExe") is string exe ? $"\"{exe.Replace('/', '\\')}\" {address}" : null;
    }

    private static string FileName(string applicationId) => $"discord-{applicationId}.desktop";

    /// <summary>The .desktop file that takes the address; false when it was there already.</summary>
    internal static bool WriteDesktopFile(string folder, string applicationId, string gameName, string exe, string? steam)
    {
        string name = new(gameName.Where(c => !char.IsControl(c)).ToArray());
        string command = steam is not null ? $"xdg-open {steam}" : Quote(exe);
        string text = $"[Desktop Entry]\nType=Application\nName={name}\nExec={command}\nNoDisplay=true\nCategories=Game;\nMimeType=x-scheme-handler/discord-{applicationId};\n";
        string file = Path.Combine(folder, FileName(applicationId));
        if (File.Exists(file) && File.ReadAllText(file) == text) return false;
        Directory.CreateDirectory(folder);
        File.WriteAllText(file, text);
        return true;
    }

    /// <summary>A path as the Desktop Entry Specification wants an argument with special characters.</summary>
    private static string Quote(string path)
    {
        var quoted = new System.Text.StringBuilder("\"");
        foreach (char c in path)
        {
            // escaped once for the quoted argument and once more for the file's strings; % starts a field code
            if (c is '"' or '`' or '$') quoted.Append(@"\\").Append(c);
            else if (c == '\\') quoted.Append(@"\\\\");
            else if (c == '%') quoted.Append("%%");
            else if (!char.IsControl(c)) quoted.Append(c);
        }
        return quoted.Append('"').ToString();
    }
}
