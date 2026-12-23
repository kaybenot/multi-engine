using MultiEngine;

namespace Samples.MainMenu;

// The Main Menu sample: the game's own code decides where the game is played (Session) and keeps it
// in a slot (SaveGames). Set Project Settings > Player > Start mode to "menu" (and Game type to
// singleplayer or both), press Play, then in the Game view:
//   N    new game: a local game in the slot "game" (an old one there is deleted first)
//   C    continue: the newest saved game
//   J    join the server at 127.0.0.1 (multiplayer / both; in play mode the play server stands in)
//   K    save now (the server saves; only in a local game)
//   P    pause / resume (the host of a local game; for friends and on a dedicated server the game's code decides)
//   O    open / close the local game to friends (host co-op, Game type both): they press J with your address
//        (in play mode test clients join the play server anyway, so it only says so)
//   Q    leave the game and go back to this menu: a local game is saved into its slot first
// (In the editor F5 stops play mode and Esc gives the mouse back to the editor, so neither is used here.)
// This package has no UI, so the menu is written to the console; with package me.ui the same calls go
// behind buttons (its "Main Menu and HUD" sample).
public sealed class MainMenuSystem : ClientSystem
{
    const string Slot = "game";
    bool _paused;

    public override void OnStart()
    {
        // A new client: offline after Leave or with Start mode "menu", already in a game with "auto".
        if (Session.Mode == SessionMode.None) ShowMenu();
    }

    public override void OnTick(float dt)
    {
        if (Net.ServerPaused != _paused)
        {
            _paused = Net.ServerPaused;
            Log.Info(_paused ? "[menu] paused (P: resume, Q: back to the menu)" : "[menu] resumed");
        }
        if (!Input.HasFocus) return;
        if (Session.Mode == SessionMode.None)
        {
            if (Input.WasPressed(Key.N) && Session.CanStartLocal)
            {
                SaveGames.Delete(Slot);  // a new game replaces the old one in the slot
                Session.StartLocal(new LocalGame { Save = Slot });
            }
            else if (Input.WasPressed(Key.C) && Session.CanStartLocal && SaveGames.Latest is { } latest)
            {
                Session.StartLocal(new LocalGame { Save = latest });
            }
            else if (Input.WasPressed(Key.J) && Session.CanConnect)
            {
                Session.Connect("127.0.0.1");
            }
            return;
        }
        if (Input.WasPressed(Key.Q)) Session.Leave();  // a new client comes, offline: its OnStart shows the menu again
        else if (Input.WasPressed(Key.P)) Session.RequestPause(!Net.ServerPaused);
        else if (Input.WasPressed(Key.K) && Session.IsLocal) Net.Send(new SaveGameRequest(Slot));
        else if (Input.WasPressed(Key.O) && Session.IsLocal && Session.CanOpenToNetwork)
        {
            if (Session.IsOpenToNetwork)
            {
                Session.CloseToNetwork();
                Log.Info("[menu] closed to friends");
            }
            else if (Session.OpenToNetwork())
            {
                Log.Info("[menu] open to friends: they join with your address (O: close)");
            }
        }
    }

    [Handler]
    void OnSession(in SessionChanged e)
    {
        if (e.Mode == SessionMode.Local) Log.Info("[menu] local game: the server runs in this client. K: save, O: open to friends, Q: save and back to the menu");
        else if (e.Mode == SessionMode.Remote) Log.Info("[menu] connecting to the server... Q: back to the menu");
    }

    [Handler]
    void OnSaved(SaveGameResult result) =>
        Log.Info(result.Ok ? $"[menu] saved into {result.Slot}" : $"[menu] could not save into {result.Slot}");

    void ShowMenu()
    {
        Log.Info("[menu] Main menu");
        if (Session.CanStartLocal)
        {
            Log.Info("[menu]   N  new game");
            if (SaveGames.Latest is { } latest) Log.Info($"[menu]   C  continue ({latest})");
        }
        if (Session.CanConnect) Log.Info("[menu]   J  join the server at 127.0.0.1");
    }
}
