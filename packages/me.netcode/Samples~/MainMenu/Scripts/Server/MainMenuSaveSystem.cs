using MultiEngine;

namespace Samples.MainMenu;

// Server side of the Main Menu sample: saves the game when the player asks. Only in a local game: on a
// shared server one player must not save (and later load) everybody's world.
public sealed class MainMenuSaveSystem : ServerSystem
{
    [Handler]
    async void OnSave(Player from, SaveGameRequest msg)
    {
        string slot = (string)msg.Slot;
        if (!Net.IsLocal)
        {
            Net.Send(from, new SaveGameResult(slot, false));
            return;
        }
        bool ok = await SaveGames.SaveAsync(slot, new SaveOptions { Title = CurrentWorld.Instance.Map });
        Net.Send(from, new SaveGameResult(slot, ok));
    }
}
