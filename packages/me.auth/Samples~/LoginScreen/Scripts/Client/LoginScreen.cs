using System.Collections.Generic;
using MultiEngine;
using MultiEngine.Authentication;

namespace Samples.Login;

// The login screen sample (packages me.auth, me.auth.ticket and me.ui): sign in with an email and a
// password (the engine's account service, templates/services/AccountService), create an account, a
// forgotten password, Steam (me.auth.steam), the browser (me.auth.oidc) or a guest. Buttons of
// providers the project does not use are hidden.
//
// The client starts offline: this system runs before there is a server, and the client connects as
// soon as a sign-in works. In play mode every test client is signed in with a dev account at once,
// so the screen never shows: to try it, set Project Settings > Auth > Play mode to "ticket" (and run
// the account service), or to "guest".
public sealed class LoginScreen : ClientSystem
{
    EntityId _ui;
    int _seen = -1;
    bool _busy;
    string? _note;

    public override void OnStart()
    {
        _ui = Ui.Open(UiDocuments.Login.Asset, order: 100, flags: UiFlags.Modal | UiFlags.Hidden);
    }

    public override void OnTick(float dt)
    {
        bool connected = Net.Self.IsValid;
        // Hidden while connected, and for a moment at start (a silent sign-in usually connects at once).
        bool show = !connected && Auth.State != AuthState.SigningIn && Auth.State != AuthState.SignedIn;
        if (show != Ui.IsShown(_ui)) Ui.Show(_ui, show);
        if (show && (Auth.Version != _seen || Auth.Prompt is not null)) Refresh();
    }

    void Refresh()
    {
        _seen = Auth.Version;
        Ui.SetVisible(_ui, UiDocuments.Login.SteamButton, Auth.HasProvider("steam"));
        Ui.SetVisible(_ui, UiDocuments.Login.BrowserButton, Auth.HasProvider("oidc"));
        Ui.SetVisible(_ui, UiDocuments.Login.GuestRow, Auth.HasProvider("guest"));
        bool accounts = Auth.HasProvider("ticket");
        foreach (var element in new[] { UiDocuments.Login.SignInEmail, UiDocuments.Login.SignInPassword, UiDocuments.Login.SignInButton, UiDocuments.Login.Links })
            Ui.SetVisible(_ui, element, accounts);

        // A device code to type on a website (oidc with "flow": "device"), the last error, or a note.
        string text = Auth.Prompt?.Message ?? (Auth.State == AuthState.Failed ? Auth.LastError?.Text : null) ?? _note ?? "";
        Ui.SetText(_ui, UiDocuments.Login.Status, text);
        Ui.SetClass(_ui, UiDocuments.Login.Status, "error", Auth.State == AuthState.Failed && Auth.Prompt is null);
    }

    void Note(string text)
    {
        _note = text;
        _seen = -1;  // redraw
    }

    string Text(UiId element) => Ui.GetText(_ui, element).Trim();

    [Handler]
    void OnClick(in UiClicked e)
    {
        if (!_busy && e.Document == _ui) Run(e.Element);
    }

    async void Run(UiId element)
    {
        _busy = true;
        try
        {
            if (element == UiDocuments.Login.SignInButton)
            {
                Note("Signing in...");
                var result = await Auth.LoginWithPasswordAsync(Text(UiDocuments.Login.SignInEmail), Ui.GetText(_ui, UiDocuments.Login.SignInPassword));
                Note(result.Succeeded ? "" : result.Error!.Text);  // succeeded: connected, the screen hides
            }
            else if (element == UiDocuments.Login.SteamButton)
            {
                Note("Asking Steam...");
                var result = await Auth.LoginAsync("steam");
                Note(result.Succeeded ? "" : result.Error!.Text);
            }
            else if (element == UiDocuments.Login.BrowserButton)
            {
                Note("Sign in in your browser, then come back here.");
                var result = await Auth.LoginAsync("oidc", new Dictionary<string, string> { ["browser"] = "1" });
                Note(result.Succeeded ? "" : result.Error!.Text);
            }
            else if (element == UiDocuments.Login.GuestButton)
            {
                var result = await Auth.LoginAsGuestAsync(Text(UiDocuments.Login.GuestName));
                Note(result.Succeeded ? "" : result.Error!.Text);
            }
            else if (element == UiDocuments.Login.RegisterButton)
            {
                var result = await TicketAccounts.RegisterAsync(Text(UiDocuments.Login.RegisterEmail), Ui.GetText(_ui, UiDocuments.Login.RegisterPassword),
                                                                Text(UiDocuments.Login.RegisterName));
                if (result.Succeeded)
                {
                    Note("Account created. We sent you an email: confirm the address, then sign in.");
                    Ui.SetVisible(_ui, UiDocuments.Login.Register, false);
                    Ui.SetVisible(_ui, UiDocuments.Login.SignIn, true);
                    Ui.SetText(_ui, UiDocuments.Login.SignInEmail, Text(UiDocuments.Login.RegisterEmail));
                }
                else
                {
                    Note(result.Error!.Text);
                }
            }
            else if (element == UiDocuments.Login.ForgotButton)
            {
                var result = await TicketAccounts.ForgotPasswordAsync(Text(UiDocuments.Login.ForgotEmail));
                Note(result.Succeeded ? "If the address has an account, a link to set a new password is on its way." : result.Error!.Text);
            }
        }
        finally
        {
            _busy = false;
        }
    }
}
