using System.Numerics;
using System.Text.Json.Nodes;
using MultiEngine;
using MultiEngine.Runtime;

namespace MultiEngine.Tests;

// Input actions without the C++ engine: a NativeInput filled by hand, evaluated frame by frame.
internal static partial class Program
{
    private const string InputSettings = """
    {
      "stickDeadzone": 0.2,
      "maps": [
        { "name": "Player", "actions": [
          { "name": "Jump", "type": "button", "bindings": [ { "path": "Keyboard/Space" }, { "path": "Gamepad/South" } ] },
          { "name": "Use", "type": "button", "interaction": "hold", "holdTime": 0.5, "bindings": [ { "path": "Keyboard/E" } ] },
          { "name": "Shoot", "type": "button", "interaction": "tap", "tapTime": 0.2, "bindings": [ { "path": "Mouse/Left" } ] },
          { "name": "Dodge", "type": "button", "interaction": "multiTap", "tapCount": 2, "tapTime": 0.2, "tapGap": 0.3,
            "bindings": [ { "path": "Keyboard/Q" } ] },
          { "name": "Drop", "type": "button", "interaction": "release", "bindings": [ { "path": "Keyboard/G" } ] },
          { "name": "Move", "type": "vector2", "bindings": [
            { "composite": "2DVector", "parts": { "up": "Keyboard/W", "down": "Keyboard/S", "left": "Keyboard/A", "right": "Keyboard/D" } },
            { "path": "Gamepad/LeftStick" } ] },
          { "name": "Zoom", "type": "axis", "bindings": [
            { "composite": "1DAxis", "parts": { "negative": "Keyboard/Minus", "positive": "Keyboard/Equals" } },
            { "path": "Mouse/ScrollY", "scaleX": 0.5 } ] },
          { "name": "Look", "type": "vector2", "bindings": [
            { "composite": "Modifier", "parts": { "modifier": "Mouse/Right", "binding": "Mouse/Delta" }, "scaleX": 0.1, "scaleY": 0.1 } ] }
        ] },
        { "name": "UI", "actions": [ { "name": "Jump", "type": "button", "bindings": [ { "path": "Keyboard/Return" } ] } ] }
      ]
    }
    """;

    private sealed unsafe class InputRig
    {
        public readonly Input Input;
        public NativeInput State;  // a field: its address stays put (the rig is a heap object, pinned while used)

        public InputRig(string settings = InputSettings)
        {
            EngineEnvironment.Set(EngineRole.Client, "", new JsonObject { ["Input"] = JsonNode.Parse(settings) });
            Input = new Input(null);
            _ = Input.Maps;  // reads the settings
        }

        public InputAction this[string name] => Input.Action(name);

        public void Frame(float dt = 1 / 60f, bool focused = true)
        {
            fixed (NativeInput* s = &State)
            {
                s->Focused = focused ? 1 : 0;
                Input.Evaluate(s, dt, focused);
                Input.EvaluatePlayers(s, dt, focused);
            }
            // what InputState::endFrame does
            fixed (NativeInput* s = &State)
            {
                for (int i = 0; i < NativeInput.KeyCount; i++) s->Pressed[i] = s->Released[i] = 0;
                s->MouseDeltaX = s->MouseDeltaY = s->Wheel = s->WheelX = 0;
                s->MousePressed = s->MouseReleased = s->GamepadPressed = s->GamepadReleased = 0;
                for (int i = 0; i < NativeInput.MaxGamepads; i++) NativeInput.Gamepad(s, i)->Pressed = NativeInput.Gamepad(s, i)->Released = 0;
                uint kept = 0;
                for (int i = 0; i < s->TouchCount; i++)
                {
                    NativeTouch t = *NativeInput.Touch(s, i);
                    if ((t.Phase & NativeTouch.Ended) != 0) continue;
                    t.Phase &= ~(NativeTouch.Began | NativeTouch.Moved);
                    t.DeltaX = t.DeltaY = 0;
                    *NativeInput.Touch(s, (int)kept++) = t;
                }
                s->TouchCount = kept;
                s->OnScreenCount = 0;
            }
        }

        // a control of the game's UI holds an action in the next frame
        public void OnScreen(string action, int player, float x, float y = 0)
        {
            fixed (NativeInput* s = &State)
                *NativeInput.OnScreen(s, (int)s->OnScreenCount++) = new NativeOnScreenControl { Action = InputAction.Hash(action), Player = player, X = x, Y = y };
        }

        // a gamepad in a slot: its own fields, and the single fields as InputState::mergeGamepads makes them
        public void Pad(int slot, GamepadButton b, bool down)
        {
            fixed (NativeInput* s = &State)
            {
                NativeGamepad* g = NativeInput.Gamepad(s, slot);
                g->Connected = 1;
                uint bit = 1u << (int)b;
                if (down && (g->Buttons & bit) == 0) g->Pressed |= bit;
                if (!down && (g->Buttons & bit) != 0) g->Released |= bit;
                g->Buttons = down ? g->Buttons | bit : g->Buttons & ~bit;
                Merge(s);
            }
        }

        public void PadStick(int slot, float x, float y)
        {
            fixed (NativeInput* s = &State)
            {
                NativeGamepad* g = NativeInput.Gamepad(s, slot);
                g->Connected = 1;
                g->Axes[0] = x;
                g->Axes[1] = y;
                Merge(s);
            }
        }

        private static void Merge(NativeInput* s)
        {
            s->GamepadButtons = 0;
            s->GamepadConnected = 0;
            for (int a = 0; a < 6; a++) s->GamepadAxes[a] = 0;
            for (int i = 0; i < NativeInput.MaxGamepads; i++)
            {
                NativeGamepad* g = NativeInput.Gamepad(s, i);
                if (g->Connected == 0) continue;
                s->GamepadConnected = 1;
                s->GamepadButtons |= g->Buttons;
                s->GamepadPressed |= g->Pressed;
                s->GamepadReleased |= g->Released;
                for (int a = 0; a < 6; a++)
                    if (MathF.Abs(g->Axes[a]) > MathF.Abs(s->GamepadAxes[a])) s->GamepadAxes[a] = g->Axes[a];
            }
        }

        public void Touch(uint id, float x, float y, bool down)
        {
            fixed (NativeInput* s = &State)
            {
                for (int i = 0; i < s->TouchCount; i++)
                {
                    NativeTouch* t = NativeInput.Touch(s, i);
                    if (t->Id != id) continue;
                    t->DeltaX += x - t->X;
                    t->DeltaY += y - t->Y;
                    t->X = x;
                    t->Y = y;
                    t->Phase |= NativeTouch.Moved;
                    if (!down) t->Phase = (t->Phase & ~NativeTouch.Down) | NativeTouch.Ended;
                    return;
                }
                if (!down) return;
                *NativeInput.Touch(s, (int)s->TouchCount++) = new NativeTouch
                    { Id = id, Phase = NativeTouch.Down | NativeTouch.Began, X = x, Y = y, Pressure = 1 };
            }
        }

        public void Key(Key key, bool down)
        {
            fixed (NativeInput* s = &State)
            {
                int k = (int)key;
                if (down && s->Keys[k] == 0) s->Pressed[k] = 1;
                if (!down && s->Keys[k] != 0) s->Released[k] = 1;
                s->Keys[k] = (byte)(down ? 1 : 0);
            }
        }

        public void Mouse(MouseButton b, bool down)
        {
            uint bit = 1u << (int)b;
            if (down && (State.MouseButtons & bit) == 0) State.MousePressed |= bit;
            if (!down && (State.MouseButtons & bit) != 0) State.MouseReleased |= bit;
            State.MouseButtons = down ? State.MouseButtons | bit : State.MouseButtons & ~bit;
        }

        public void Stick(float x, float y)
        {
            fixed (NativeInput* s = &State)
            {
                s->GamepadAxes[0] = x;
                s->GamepadAxes[1] = y;
            }
        }
    }

    private static unsafe void InputButtons()
    {
        Equal(NativeInput.Size, sizeof(NativeInput), "NativeInput mirrors me::InputState");
        var rig = new InputRig();
        rig.Key(Key.Space, true);
        rig.Frame();
        var jump = rig["Jump"];
        Check(jump.Triggered && jump.WasPressed && jump.IsPressed && !jump.WasReleased, "pressed");
        Equal(1f, jump.Value, "button value");
        rig.Frame();
        Check(!jump.Triggered && !jump.WasPressed && jump.IsPressed, "held: triggered only once");
        rig.Key(Key.Space, false);
        rig.Frame();
        Check(!jump.IsPressed && jump.WasReleased && !jump.Triggered, "released");

        // down and up between two frames (a slow frame): it still counts as a press and a release
        rig.Key(Key.Space, true);
        rig.Key(Key.Space, false);
        rig.Frame();
        Check(jump.Triggered && jump.WasPressed && jump.WasReleased && !jump.IsPressed, "press + release in one frame");

        // a second binding of the same action
        fixed (NativeInput* s = &rig.State)
        {
            s->GamepadButtons = 1u << (int)GamepadButton.South;
            s->GamepadPressed = s->GamepadButtons;
        }
        rig.Frame();
        Check(jump.Triggered, "gamepad binding");
        rig.State.GamepadButtons = 0;
        rig.State.GamepadReleased = 1u << (int)GamepadButton.South;
        rig.Frame();

        // Release interaction
        var drop = rig["Drop"];
        rig.Key(Key.G, true);
        rig.Frame();
        Check(!drop.Triggered && drop.IsPressed, "release: not on press");
        rig.Key(Key.G, false);
        rig.Frame();
        Check(drop.Triggered, "release: on release");

        // "Map/Action" picks the map; plain names the first map that has it
        rig.Key(Key.Return, true);
        rig.Frame();
        Check(rig["UI/Jump"].Triggered && !rig["Jump"].Triggered, "same action name in two maps");
        rig.Key(Key.Return, false);
        rig.Frame();
    }

    private static void InputInteractions()
    {
        var rig = new InputRig();
        // Hold: triggers once, after 0.5 s
        var use = rig["Use"];
        rig.Key(Key.E, true);
        int triggered = 0;
        for (int i = 0; i < 10; i++)  // 1/8 s per frame: exact in binary
        {
            rig.Frame(0.125f);
            if (use.Triggered) triggered++;
            if (i == 2) Check(MathF.Abs(use.HoldProgress - 0.5f) < 1e-5f, $"hold progress {use.HoldProgress}");
            if (i == 3) Equal(0, triggered, "held 0.375 s: not yet");
            if (i == 4) Equal(1, triggered, "held 0.5 s: triggered");
        }
        Equal(1, triggered, "hold triggers once");
        rig.Key(Key.E, false);
        rig.Frame(0.1f);
        Check(!use.Triggered && use.HoldProgress == 0, "let go");
        rig.Key(Key.E, true);
        rig.Frame(0.1f);
        rig.Key(Key.E, false);
        rig.Frame(0.1f);
        Check(!use.Triggered, "too short for a hold");

        // Tap: let go quickly
        var shoot = rig["Shoot"];
        rig.Mouse(MouseButton.Left, true);
        rig.Frame(0.05f);
        Check(!shoot.Triggered, "tap: not on press");
        rig.Mouse(MouseButton.Left, false);
        rig.Frame(0.05f);
        Check(shoot.Triggered, "tap: quick release");
        rig.Mouse(MouseButton.Left, true);
        for (int i = 0; i < 5; i++) rig.Frame(0.1f);
        rig.Mouse(MouseButton.Left, false);
        rig.Frame(0.1f);
        Check(!shoot.Triggered, "tap: held too long");

        // Multi tap: two quick taps
        var dodge = rig["Dodge"];
        rig.Key(Key.Q, true);
        rig.Frame(0.05f);
        rig.Key(Key.Q, false);
        rig.Frame(0.05f);
        Check(!dodge.Triggered, "first tap");
        rig.Frame(0.1f);
        rig.Key(Key.Q, true);
        rig.Frame(0.05f);
        rig.Key(Key.Q, false);
        rig.Frame(0.05f);
        Check(dodge.Triggered, "double tap");
        // too slow: a new series
        rig.Key(Key.Q, true);
        rig.Frame(0.05f);
        rig.Key(Key.Q, false);
        rig.Frame(0.05f);
        for (int i = 0; i < 5; i++) rig.Frame(0.1f);
        rig.Key(Key.Q, true);
        rig.Frame(0.05f);
        rig.Key(Key.Q, false);
        rig.Frame(0.05f);
        Check(!dodge.Triggered, "pause too long between taps");
    }

    private static void InputValues()
    {
        var rig = new InputRig();
        var move = rig["Move"];
        rig.Key(Key.W, true);
        rig.Key(Key.D, true);
        rig.Frame();
        Check(Vector2.Distance(move.Vector, Vector2.Normalize(new Vector2(1, 1))) < 1e-5f, $"diagonal is normalized: {move.Vector}");
        Check(move.Triggered && MathF.Abs(move.Value - 1) < 1e-5f, "vector length");
        rig.Key(Key.W, false);
        rig.Key(Key.D, false);
        rig.Stick(0.1f, 0.1f);
        rig.Frame();
        Equal(Vector2.Zero, move.Vector, "inside the dead zone");
        Check(!move.Triggered, "zero is not triggered");
        rig.Stick(0.6f, 0);
        rig.Frame();
        Check(MathF.Abs(move.Vector.X - 0.5f) < 1e-5f, $"rescaled past the dead zone: {move.Vector}");  // (0.6 - 0.2) / 0.8
        rig.Key(Key.A, true);
        rig.Frame();
        Equal(new Vector2(-1, 0), move.Vector, "the strongest binding wins");
        rig.Key(Key.A, false);
        rig.Stick(0, 0);

        var zoom = rig["Zoom"];
        rig.Key(Key.Equals, true);
        rig.Frame();
        Equal(1f, zoom.Value, "1D axis positive");
        rig.Key(Key.Equals, false);
        rig.Key(Key.Minus, true);
        rig.Frame();
        Equal(-1f, zoom.Value, "1D axis negative");
        rig.Key(Key.Minus, false);
        rig.State.Wheel = 4;
        rig.Frame();
        Equal(2f, zoom.Value, "scale of a binding");

        var look = rig["Look"];
        rig.State.MouseDeltaX = 10;
        rig.State.MouseDeltaY = 20;
        rig.Frame();
        Equal(Vector2.Zero, look.Vector, "modifier not held");
        rig.Mouse(MouseButton.Right, true);
        rig.State.MouseDeltaX = 10;
        rig.State.MouseDeltaY = 20;
        rig.Frame();
        Check(Vector2.Distance(look.Vector, new Vector2(1, -2)) < 1e-5f, $"mouse delta (Y up) scaled: {look.Vector}");
    }

    private static unsafe void InputMapsAndRebinding()
    {
        var rig = new InputRig();
        var jump = rig["Jump"];
        rig.Input.Map("Player")!.Enabled = false;
        rig.Key(Key.Space, true);
        rig.Frame();
        Check(!jump.Triggered && !jump.IsPressed && !jump.Enabled, "disabled map reads as nothing");
        rig.Input.Map("Player")!.Enabled = true;
        rig.Frame(focused: false);
        Check(!jump.IsPressed, "no focus reads as nothing");
        rig.Key(Key.Space, false);
        rig.Frame();

        var missing = rig["NoSuchAction"];
        Check(!missing.Triggered && missing.Value == 0, "an unknown action is inert");

        jump.SetBinding(0, "Keyboard/J");
        Equal("J", jump.Bindings[0].DisplayName, "display name");
        rig.Key(Key.J, true);
        rig.Frame();
        Check(jump.Triggered, "rebound");
        rig.Key(Key.J, false);
        rig.Frame();
        rig["Move"].SetBinding(0, "Keyboard/I", "up");
        Equal("I/S/A/D", rig["Move"].Bindings[0].DisplayName, "composite part rebound");
        jump.ResetBinding(0);
        Equal("Keyboard/Space", jump.Bindings[0].Path, "reset");
        bool threw = false;
        try { jump.SetBinding(0, "Keyboard/Nope"); }
        catch (ArgumentException) { threw = true; }
        Check(threw, "unknown control rejected");

        fixed (NativeInput* s = &rig.State)
        {
            s->Pressed[(int)Key.K] = 1;
            Equal("Keyboard/K", InputControls.FirstPressed(s), "pressed control");
        }
    }

    private static unsafe void InputLocalPlayers()
    {
        Equal(NativeGamepad.Size, sizeof(NativeGamepad), "NativeGamepad mirrors me::InputState::Gamepad");
        Equal(NativeTouch.Size, sizeof(NativeTouch), "NativeTouch mirrors me::InputState::Touch");
        var rig = new InputRig();
        var one = rig.Input.Player(0);
        var two = rig.Input.Player(1);
        Check(ReferenceEquals(one, rig.Input.Player(0)), "a player's input is kept");
        Equal(1, two.PlayerIndex, "player index");
        Check(one.KeyboardAndMouse && !two.KeyboardAndMouse, "the keyboard is player 0's");
        rig.Frame();

        // gamepad 1 jumps: player 1 jumps, player 0 does not; the client's input (every device) does
        rig.Pad(1, GamepadButton.South, true);
        rig.Frame();
        Check(two.Action("Jump").Triggered && !one.Action("Jump").Triggered, "slot 1 plays player 1");
        Check(rig["Jump"].Triggered, "any gamepad plays the client's input");
        rig.Pad(1, GamepadButton.South, false);
        rig.PadStick(0, 0, 1);
        rig.Frame();
        Equal(1f, one.Action("Move").Vector.Y, "player 0 moves with gamepad 0");
        Equal(0f, two.Action("Move").Vector.Y, "player 1 does not");
        rig.PadStick(0, 0, 0);

        // the keyboard: player 0 only (until another player takes it)
        rig.Key(Key.Space, true);
        rig.Frame();
        Check(one.Action("Jump").Triggered && !two.Action("Jump").Triggered, "keyboard plays player 0");
        rig.Key(Key.Space, false);
        rig.Frame();

        // players pick their gamepad ("press Start to join"): player 1 takes slot 3
        two.GamepadSlot = 3;
        rig.Pad(3, GamepadButton.South, true);
        rig.Frame();
        Check(two.Action("Jump").Triggered, "a player's gamepad slot can change");
        rig.Pad(3, GamepadButton.South, false);
        rig.Frame();

        // each player's maps are their own
        two.Map("Player")!.Enabled = false;
        rig.Key(Key.Space, true);
        rig.Frame();
        Check(one.Action("Jump").Triggered, "player 0 keeps its map");
        rig.Key(Key.Space, false);
        rig.Frame();

        bool threw = false;
        try { rig.Input.Player(Input.MaxPlayers); }
        catch (ArgumentOutOfRangeException) { threw = true; }
        Check(threw, "players are 0..MaxPlayers-1");
    }

    private const string TouchSettings = """
    {
      "maps": [ { "name": "Touch", "actions": [
        { "name": "Tap", "type": "button", "interaction": "tap", "tapTime": 0.3, "bindings": [ { "path": "Touch/Press" } ] },
        { "name": "Point", "type": "vector2", "bindings": [ { "path": "Touch/Position" } ] },
        { "name": "Swipe", "type": "vector2", "bindings": [ { "path": "Touch/Delta" } ] }
      ] } ]
    }
    """;

    private static unsafe void InputTouch()
    {
        var rig = new InputRig(TouchSettings);
        rig.Touch(7, 100, 200, true);
        fixed (NativeInput* s = &rig.State) Equal("Touch/Press", InputControls.FirstPressed(s) ?? "", "listening hears a touch");
        rig.Frame();
        var tap = rig["Tap"];
        Check(tap.IsPressed && tap.WasPressed && !tap.Triggered, "a finger down presses Touch/Press");
        Equal(new Vector2(100, 200), rig["Point"].Vector, "Touch/Position");
        // a second finger: the first stays the primary touch
        rig.Touch(8, 500, 500, true);
        rig.Touch(7, 110, 190, true);
        rig.Frame();
        Equal(new Vector2(110, 190), rig["Point"].Vector, "the primary touch is the first finger");
        Equal(new Vector2(10, 10), rig["Swipe"].Vector, "Touch/Delta: + up like Mouse/Delta");
        rig.Touch(7, 110, 190, false);
        rig.Frame();
        Check(tap.Triggered && tap.WasReleased, "a quick touch is a tap");
        // the first finger is gone: the second one is the primary touch now
        rig.Frame();
        Equal(new Vector2(500, 500), rig["Point"].Vector, "the next finger becomes the primary touch");
        Check(tap.IsPressed, "and it is still down");
        rig.Touch(8, 500, 500, false);
        rig.Frame();
        rig.Frame();
        Check(!tap.IsPressed && rig["Point"].Vector == Vector2.Zero, "no fingers: nothing");
    }

    private static unsafe void InputOnScreen()
    {
        Equal(NativeOnScreenControl.Size, sizeof(NativeOnScreenControl), "NativeOnScreenControl mirrors me::InputState::OnScreenControl");
        Equal(0x71661da5u, InputAction.Hash("Player/Jump"), "the name's hash is me::inputActionHash");
        var rig = new InputRig();
        var one = rig.Input.Player(0);
        var two = rig.Input.Player(1);

        // a button on the screen plays its action, by the full name or the short one
        rig.OnScreen("Player/Jump", -1, 1);
        rig.Frame();
        Check(rig["Player/Jump"].Triggered && rig["Player/Jump"].IsPressed, "an on-screen button presses the action");
        Check(one.Action("Player/Jump").Triggered && !two.Action("Player/Jump").Triggered, "it is of whoever has the touch screen");
        rig.Frame();
        Check(rig["Player/Jump"].WasReleased, "let go: released");
        rig.OnScreen("Jump", 1, 1);
        rig.Frame();
        Check(two.Action("Player/Jump").Triggered && !one.Action("Player/Jump").Triggered, "a player's own control plays that player");
        rig.Frame();

        // a stick; the keyboard still works, the stronger one wins
        rig.OnScreen("Player/Move", -1, 0.3f, -0.4f);
        rig.Frame();
        Equal(new Vector2(0.3f, -0.4f), rig["Move"].Vector, "an on-screen stick");
        rig.Key(Key.D, true);
        rig.OnScreen("Player/Move", -1, 0.3f, -0.4f);
        rig.Frame();
        Equal(new Vector2(1, 0), rig["Move"].Vector, "a key pushes farther");
        rig.Key(Key.D, false);
        rig.Frame();
        // two buttons of a d-pad: a diagonal of length 1
        rig.OnScreen("Player/Move", -1, 1, 0);
        rig.OnScreen("Player/Move", -1, 0, 1);
        rig.Frame();
        Check(Vector2.Distance(rig["Move"].Vector, Vector2.Normalize(new Vector2(1, 1))) < 1e-5f, "buttons of one action add up");
        rig.Input.Map("Player")!.Enabled = false;
        rig.OnScreen("Player/Jump", -1, 1);
        rig.Frame();
        Check(!rig["Player/Jump"].IsPressed, "a disabled map ignores them");
    }

    private static unsafe void InputRumble()
    {
        _ = new InputRig();  // the settings
        var state = (NativeInput*)System.Runtime.InteropServices.NativeMemory.AllocZeroed((nuint)sizeof(NativeInput));
        try
        {
            var input = new Input(state);
            float Motor(int slot, int motor) => NativeInput.Gamepad(state, slot)->Rumble[motor];
            void Used(InputDeviceKind device, int pad = 0)
            {
                state->LastDevice = (int)device;
                state->LastGamepad = pad;
            }

            input.Rumble(1, 1);
            Equal(0f, Motor(0, 0), "a player with the keyboard feels nothing");
            Used(InputDeviceKind.Gamepad, 2);
            input.Rumble(0.5f, 0.2f, 0.3f);
            Check(Motor(2, 0) == 0.5f && Motor(2, 1) == 0.2f && Motor(0, 0) == 0, "the gamepad used last rumbles from this frame on");
            input.Rumble(0.1f, 0.6f, 0.1f);
            Check(Motor(2, 0) == 0.5f && Motor(2, 1) == 0.6f, "several at once: the strongest per motor");
            input.UpdateRumble(0.2f);
            Check(Motor(2, 0) == 0.5f && Motor(2, 1) == 0.2f, "the short one ended");
            input.RumbleScale = 0.5f;
            input.UpdateRumble(0);
            Equal(0.25f, Motor(2, 0), "the options menu's scale applies to what runs");
            input.RumbleScale = 1;
            input.UpdateRumble(0.2f);
            Equal(0f, Motor(2, 0), "it ends");

            // a local player's own gamepad, whatever was used last
            var second = input.Player(1);
            second.Rumble(3, float.NaN);
            Check(Motor(1, 0) == 1 && Motor(1, 1) == 0, "player 1's gamepad, values within 0..1");
            second.GamepadSlot = -1;
            second.Rumble(1, 1);  // no gamepad: nothing
            input.StopRumble();
            Equal(0f, Motor(1, 0), "the client's input stops everyone's");

            // a gamepad by slot, its triggers, until it is stopped
            input.Gamepad(3).RumbleTriggers(0.4f, 0.8f, float.PositiveInfinity);
            input.UpdateRumble(1000);
            Check(Motor(3, 2) == 0.4f && Motor(3, 3) == 0.8f && Motor(3, 0) == 0, "trigger motors, for as long as asked");
            input.Gamepad(3).StopRumble();
            Equal(0f, Motor(3, 3), "stopped");
            input.Rumble(1, 1, 0);
            input.Rumble(1, 1, float.NaN);
            Equal(0f, Motor(2, 0), "no time: nothing");
        }
        finally
        {
            System.Runtime.InteropServices.NativeMemory.Free(state);
        }
    }
}
