using MultiEngine;

namespace Samples.MainMenu;

// Server side of the Main Menu sample: saves the game when the player asks. Only the host of a
// local game may: a friend who joined it, or a player of a shared server, must not save everybody's world.
public sealed class MainMenuSaveSystem : ServerSystem
{
    [Handler]
    async void OnSave(Player from, SaveGameRequest msg)
    {
        string slot = (string)msg.Slot;
        if (!Net.IsHost(from))
        {
            Net.Send(from, new SaveGameResult(slot, false));
            return;
        }
        bool ok = await SaveGames.SaveAsync(slot, new SaveOptions { Title = CurrentWorld.Instance.Map });
        Net.Send(from, new SaveGameResult(slot, ok));
    }
}
