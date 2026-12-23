using System.Numerics;
using MultiEngine;

namespace Samples.TouchControls;

// Controls for a touch screen: a stick that appears under the left thumb, Jump and Fire buttons for the right one.
// They play the project's input actions (Player/Move, Player/Jump, Player/Fire: a new project has them), so game code
// reads Input.Action(...) as always and does not know about them.
//
// The document shows itself only while the player uses the touch screen. To try it with a mouse, open it without
// UiFlags.TouchOnly. To look around with the other thumb, add a Touch/Delta binding to Player/Look: a finger that is
// on no control is the game's, whatever the thumb on the stick does.
public sealed class TouchControlsSystem : ClientSystem
{
    EntityId _controls;

    public override void OnStart() =>
        _controls = Ui.Open(UiDocuments.TouchControls.Asset, order: -10, flags: UiFlags.TouchOnly);  // under the menus

    public override void OnTick(float dt)
    {
        Vector2 move = Input.Action("Player/Move").Vector;
        bool jump = Input.Action("Player/Jump").IsPressed, fire = Input.Action("Player/Fire").IsPressed;
        Ui.SetText(_controls, UiDocuments.TouchControls.Values, $"Move {move.X:0.00}, {move.Y:0.00}{(jump ? "  Jump" : "")}{(fire ? "  Fire" : "")}");

        // the gamepad answers the same action (nothing happens while the player uses the keyboard or the touch screen)
        if (Input.Action("Player/Fire").Triggered) Input.Rumble(0.6f, 0.3f, 0.15f);
    }
}
