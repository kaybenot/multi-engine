using MultiEngine;

namespace Samples.MainMenu;

// The Main Menu sample: the game's own code decides where the game is played (Session).
// Set Project Settings > Player > Start mode to "menu" (and Game type to singleplayer or both), press
// Play, then in the Game view:
//   N    new game: a local game, the server runs inside this client (singleplayer / both)
//   J    join the server at 127.0.0.1 (multiplayer / both; in play mode the play server stands in)
//   P    pause / resume (a local game pauses at once; a dedicated server asks the game's code)
//   Esc  leave the game and go back to this menu (the client starts again offline)
// This package has no UI, so the menu is written to the console; with package me.ui the same calls go
// behind buttons (its "Main Menu and HUD" sample).
public sealed class MainMenuSystem : ClientSystem
{
    public override void OnStart()
    {
        // A new client: offline after Leave or with Start mode "menu", already in a game with "auto".
        if (Session.Mode == SessionMode.None) ShowMenu();
    }

    public override void OnTick(float dt)
    {
        if (!Input.HasFocus) return;
        if (Session.Mode == SessionMode.None)
        {
            if (Input.WasPressed(Key.N) && Session.CanStartLocal) Session.StartLocal(new LocalGame());
            else if (Input.WasPressed(Key.J) && Session.CanConnect) Session.Connect("127.0.0.1");
        }
        else if (Input.WasPressed(Key.Escape))
        {
            Session.Leave();  // a new client comes, offline: its OnStart shows the menu again
        }
        else if (Input.WasPressed(Key.P))
        {
            Session.RequestPause(!Net.ServerPaused);
        }
        if (Net.ServerPaused != _paused)
        {
            _paused = Net.ServerPaused;
            Log.Info(_paused ? "[menu] paused (P: resume, Esc: back to the menu)" : "[menu] resumed");
        }
    }

    bool _paused;

    [Handler]
    void OnSession(in SessionChanged e)
    {
        if (e.Mode == SessionMode.Local) Log.Info("[menu] local game: the server runs in this client. Esc: back to the menu");
        else if (e.Mode == SessionMode.Remote) Log.Info("[menu] connecting to the server... Esc: back to the menu");
    }

    void ShowMenu()
    {
        Log.Info("[menu] Main menu");
        if (Session.CanStartLocal) Log.Info("[menu]   N  new game (local)");
        if (Session.CanConnect) Log.Info("[menu]   J  join the server at 127.0.0.1");
    }
}
