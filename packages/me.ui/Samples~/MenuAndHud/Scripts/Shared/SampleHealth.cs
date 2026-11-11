using MultiEngine;

namespace Samples.UiMenu;

// What the sample's HUD shows: bindings in Hud.meui read it ("HP {SampleHealth.Current} / {SampleHealth.Max}").
// A real game binds to the player's replicated components the same way.
[Component("Samples.UiMenu.SampleHealth")]
public partial struct SampleHealth : IComponent
{
    public int Current;
    public int Max;

    public SampleHealth()
    {
        Current = 100;
        Max = 100;
    }
}

// Sent when the sample's player loses health: the HUD's health bar reacts to it (react in Hud.meui).
[Event("Samples.UiMenu.Damaged")]
public partial struct Damaged : IEvent
{
    public EntityId Entity;
    public int Amount;
}
