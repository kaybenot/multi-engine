using MultiEngine;

namespace Samples.UiMenu;

// The UI sample: a main menu (modal: the game gets no input while it is open) with a settings panel,
// driven by gamepad, keyboard or mouse, and a HUD whose health bar is bound to a component and
// flashes when a Damaged event comes. Press Esc in the Game view to bring the menu back.
//
// Most of it is in the documents (MainMenu.meui, Hud.meui, Theme.meuss: open them in the UI Builder):
// showing / hiding panels, the volume label, the health bar and its reaction. This code only opens
// them and does what the UI cannot know.
public sealed class MenuAndHudSystem : ClientSystem
{
    EntityId _menu, _hud, _player;
    float _timer;

    public override void OnStart()
    {
        // a local stand-in for the player's character
        _player = World.Create();
        World.Add(_player, "MultiEngine.ClientOnly");
        World.Add(_player, new SampleHealth());

        _hud = Ui.Open(UiDocuments.Hud.Asset, order: 0, flags: UiFlags.PassThrough | UiFlags.Hidden, source: _player);
        _menu = Ui.Open(UiDocuments.MainMenu.Asset, order: 10, flags: UiFlags.Modal);
    }

    public override void OnTick(float dt)
    {
        if (Ui.IsShown(_menu)) return;  // modal: the game waits
        if (Input.HasFocus && Input.WasPressed(Key.Escape))
        {
            Ui.Hide(_hud);
            Ui.Show(_menu);
            return;
        }
        // something hurts the player every 2 seconds
        _timer += dt;
        if (_timer < 2f) return;
        _timer = 0f;
        ref var health = ref World.Get<SampleHealth>(_player);
        health.Current = health.Current > 10 ? health.Current - 10 : health.Max;
        Events.Emit(new Damaged { Entity = _player, Amount = 10 });
    }

    [Handler]
    void OnClick(in UiClicked e)
    {
        if (e.Element == UiDocuments.MainMenu.Play)
        {
            Ui.Hide(_menu);
            Ui.Show(_hud);
        }
        else if (e.Element == UiDocuments.MainMenu.Quit)
        {
            Log.Info("UI sample: Quit (a game would close here)");
        }
    }

    [Handler]
    void OnChanged(in UiValueChanged e)
    {
        if (e.Element == UiDocuments.MainMenu.Music) Log.Info($"UI sample: music {(e.Index == 1 ? "on" : "off")}");
        else if (e.Element == UiDocuments.MainMenu.Quality) Log.Info($"UI sample: quality {e.Index}");
    }

    [Handler]
    void OnSubmitted(in UiSubmitted e)
    {
        if (e.Element == UiDocuments.MainMenu.PlayerName)
            Log.Info($"UI sample: hello, {Ui.GetText(_menu, UiDocuments.MainMenu.PlayerName)}");
    }
}
