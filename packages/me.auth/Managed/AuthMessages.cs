using System.Globalization;

namespace MultiEngine.Authentication;

/// <summary>What the player reads for each code (Polish and English; other languages: English).</summary>
internal static class AuthMessages
{
    private static readonly Dictionary<string, (string En, string Pl)> s_texts = new(StringComparer.Ordinal)
    {
        [RejectCodes.Version] = ("The game needs an update to play on this server.", "Gra wymaga aktualizacji, żeby grać na tym serwerze."),
        [RejectCodes.Schema] = ("The game and the server are different versions. Update the game.", "Gra i serwer są w różnych wersjach. Zaktualizuj grę."),
        [RejectCodes.ServerFull] = ("The server is full. Try again later.", "Serwer jest pełny. Spróbuj później."),
        [RejectCodes.NoMap] = ("The server is not ready yet. Try again later.", "Serwer nie jest jeszcze gotowy. Spróbuj później."),
        [RejectCodes.ProviderNotAccepted] = ("This server does not take this kind of account.", "Ten serwer nie przyjmuje tego rodzaju konta."),
        [RejectCodes.AuthFailed] = ("Signing in failed. Sign in again.", "Logowanie nie powiodło się. Zaloguj się ponownie."),
        [RejectCodes.AuthExpired] = ("Your sign-in has expired. Sign in again.", "Logowanie wygasło. Zaloguj się ponownie."),
        [RejectCodes.AuthUnavailable] = ("The sign-in service is not answering. Try again in a moment.", "Usługa logowania nie odpowiada. Spróbuj za chwilę."),
        [RejectCodes.AuthTimeout] = ("Signing in took too long. Try again.", "Logowanie trwało zbyt długo. Spróbuj ponownie."),
        [RejectCodes.AuthNotConfigured] = ("The server has no sign-in set up.", "Serwer nie ma skonfigurowanego logowania."),
        [RejectCodes.Banned] = ("This account is banned.", "To konto jest zablokowane."),
        [RejectCodes.NotWhitelisted] = ("This server is only for invited players.", "Ten serwer jest tylko dla zaproszonych graczy."),
        [RejectCodes.Rejected] = ("The server did not let you in.", "Serwer cię nie wpuścił."),
        [RejectCodes.DuplicateLogin] = ("This account signed in somewhere else.", "To konto zalogowało się w innym miejscu."),
        [RejectCodes.Kicked] = ("You were removed from the game.", "Usunięto cię z gry."),
        [RejectCodes.Shutdown] = ("The server is shutting down.", "Serwer się wyłącza."),
        [RejectCodes.ServerUnreachable] = ("The server is not answering. Check its address and that it is running.", "Serwer nie odpowiada. Sprawdź jego adres i czy działa."),
        ["invalid_credentials"] = ("Wrong email or password.", "Nieprawidłowy e-mail lub hasło."),
        ["email_not_confirmed"] = ("Confirm your email address first: we sent you a link.", "Najpierw potwierdź adres e-mail: wysłaliśmy ci link."),
        ["account_locked"] = ("Too many attempts. Wait a few minutes.", "Zbyt wiele prób. Odczekaj kilka minut."),
        ["weak_password"] = ("The password is too short.", "Hasło jest za krótkie."),
        ["invalid_email"] = ("That is not an email address.", "To nie jest adres e-mail."),
        ["invalid_name"] = ("A name has 1 to 32 characters.", "Nazwa ma od 1 do 32 znaków."),
        ["invalid_link"] = ("The link has expired or was used already.", "Link wygasł albo został już użyty."),
        ["steam_not_running"] = ("Start Steam and sign in to it.", "Uruchom Steam i zaloguj się w nim."),
        ["steam_unavailable"] = ("Steam is not available for this game.", "Steam nie jest dostępny dla tej gry."),
        ["steam_first_player_only"] = ("Only the first player can sign in with Steam.", "Przez Steam może się zalogować tylko pierwszy gracz."),
        ["already_signed_in"] = ("You are already signed in.", "Jesteś już zalogowany."),
        ["cancelled"] = ("Signing in was cancelled.", "Logowanie przerwane."),
    };

    public static string Describe(string code, CultureInfo culture)
    {
        bool polish = culture.TwoLetterISOLanguageName == "pl";
        if (s_texts.TryGetValue(code, out var t)) return polish ? t.Pl : t.En;
        return polish ? "Nie udało się zalogować." : "Signing in failed.";
    }
}
