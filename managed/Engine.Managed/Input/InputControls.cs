using System.Numerics;

namespace MultiEngine;

/// <summary>What kind of value a control (or an action) gives.</summary>
public enum InputControlKind
{
    /// <summary>0 or 1, with presses and releases (keys, mouse and gamepad buttons).</summary>
    Button,
    /// <summary>One number: a trigger (0..1), a stick axis (-1..1), the wheel, mouse movement.</summary>
    Axis,
    /// <summary>Two numbers: a stick, the d-pad, mouse movement, the cursor position.</summary>
    Vector2,
}

/// <summary>One control of a device, as named in binding paths (<c>Keyboard/W</c>, <c>Mouse/Delta</c>, <c>Gamepad/LeftStick</c>).</summary>
/// <remarks>The C++ editor has the same table (core/src/core/InputControls.cpp): change both together.</remarks>
internal sealed record InputControl(string Path, string DisplayName, InputControlKind Kind, InputControls.Source Source, int Code);

/// <summary>The controls input actions can be bound to, and how their values are read from <see cref="NativeInput"/>.</summary>
internal static unsafe class InputControls
{
    public enum Source { Key, MouseButton, MouseValue, GamepadButton, GamepadValue, Touch }

    // Codes of mouse / gamepad controls that are not buttons (the same numbers as InputControls.cpp).
    public const int MouseDelta = 100, MouseDeltaX = 101, MouseDeltaY = 102, MouseScroll = 103, MouseScrollX = 104, MouseScrollY = 105, MousePosition = 106;
    public const int PadLeftStick = 100, PadLeftStickX = 101, PadLeftStickY = 102, PadRightStick = 103, PadRightStickX = 104, PadRightStickY = 105,
                     PadLeftTrigger = 106, PadRightTrigger = 107, PadDpad = 108;
    public const int TouchPress = 0, TouchPosition = 100, TouchDelta = 101;

    private static readonly Dictionary<string, InputControl> s_byPath = Build();
    private static readonly Dictionary<int, InputControl> s_byKey = s_byPath.Values.Where(c => c.Source == Source.Key).ToDictionary(c => c.Code);

    public static IEnumerable<InputControl> All => s_byPath.Values;

    public static InputControl? Find(string? path) => path != null && s_byPath.TryGetValue(path, out var c) ? c : null;

    private static Dictionary<string, InputControl> Build()
    {
        var list = new List<InputControl>();
        foreach (Key key in Enum.GetValues<Key>())
        {
            string name = key.ToString();
            string display = name.Length == 2 && name[0] == 'D' && char.IsDigit(name[1]) ? name[1..] : name;
            list.Add(new InputControl("Keyboard/" + name, display, InputControlKind.Button, Source.Key, (int)key));
        }
        foreach (MouseButton b in Enum.GetValues<MouseButton>())
            list.Add(new InputControl("Mouse/" + b, b + " Button", InputControlKind.Button, Source.MouseButton, (int)b));
        list.Add(new InputControl("Mouse/Delta", "Movement", InputControlKind.Vector2, Source.MouseValue, MouseDelta));
        list.Add(new InputControl("Mouse/DeltaX", "Movement X", InputControlKind.Axis, Source.MouseValue, MouseDeltaX));
        list.Add(new InputControl("Mouse/DeltaY", "Movement Y", InputControlKind.Axis, Source.MouseValue, MouseDeltaY));
        list.Add(new InputControl("Mouse/Scroll", "Wheel", InputControlKind.Vector2, Source.MouseValue, MouseScroll));
        list.Add(new InputControl("Mouse/ScrollX", "Wheel (horizontal)", InputControlKind.Axis, Source.MouseValue, MouseScrollX));
        list.Add(new InputControl("Mouse/ScrollY", "Wheel (vertical)", InputControlKind.Axis, Source.MouseValue, MouseScrollY));
        list.Add(new InputControl("Mouse/Position", "Cursor Position", InputControlKind.Vector2, Source.MouseValue, MousePosition));
        foreach (GamepadButton b in Enum.GetValues<GamepadButton>())
        {
            string name = b switch { GamepadButton.LeftStick => "LeftStickPress", GamepadButton.RightStick => "RightStickPress", _ => b.ToString() };
            list.Add(new InputControl("Gamepad/" + name, name, InputControlKind.Button, Source.GamepadButton, (int)b));
        }
        list.Add(new InputControl("Gamepad/LeftStick", "Left Stick", InputControlKind.Vector2, Source.GamepadValue, PadLeftStick));
        list.Add(new InputControl("Gamepad/LeftStickX", "Left Stick X", InputControlKind.Axis, Source.GamepadValue, PadLeftStickX));
        list.Add(new InputControl("Gamepad/LeftStickY", "Left Stick Y", InputControlKind.Axis, Source.GamepadValue, PadLeftStickY));
        list.Add(new InputControl("Gamepad/RightStick", "Right Stick", InputControlKind.Vector2, Source.GamepadValue, PadRightStick));
        list.Add(new InputControl("Gamepad/RightStickX", "Right Stick X", InputControlKind.Axis, Source.GamepadValue, PadRightStickX));
        list.Add(new InputControl("Gamepad/RightStickY", "Right Stick Y", InputControlKind.Axis, Source.GamepadValue, PadRightStickY));
        list.Add(new InputControl("Gamepad/LeftTrigger", "Left Trigger", InputControlKind.Axis, Source.GamepadValue, PadLeftTrigger));
        list.Add(new InputControl("Gamepad/RightTrigger", "Right Trigger", InputControlKind.Axis, Source.GamepadValue, PadRightTrigger));
        list.Add(new InputControl("Gamepad/Dpad", "D-Pad", InputControlKind.Vector2, Source.GamepadValue, PadDpad));
        // the primary touch: the first finger on the screen
        list.Add(new InputControl("Touch/Press", "Press", InputControlKind.Button, Source.Touch, TouchPress));
        list.Add(new InputControl("Touch/Position", "Position", InputControlKind.Vector2, Source.Touch, TouchPosition));
        list.Add(new InputControl("Touch/Delta", "Movement", InputControlKind.Vector2, Source.Touch, TouchDelta));
        return list.ToDictionary(c => c.Path, StringComparer.Ordinal);
    }

    /// <summary>The binding path of a key, or null.</summary>
    public static string? KeyPath(int scancode) => s_byKey.TryGetValue(scancode, out var c) ? c.Path : null;

    /// <summary>Settings that shape raw values (Project Settings > Input).</summary>
    public readonly record struct Shaping(float StickDeadzone, float PressPoint);

    /// <summary>The control's value now (buttons 0 / 1, axes in X), and whether it went down / up this frame.</summary>
    public static Vector2 Read(InputControl c, NativeInput* s, in Shaping shaping, out bool pressed, out bool released)
    {
        pressed = released = false;
        switch (c.Source)
        {
            case Source.Key:
                if ((uint)c.Code >= NativeInput.KeyCount) return default;
                pressed = s->Pressed[c.Code] != 0;
                released = s->Released[c.Code] != 0;
                return new Vector2(s->Keys[c.Code] != 0 ? 1 : 0, 0);
            case Source.MouseButton:
            {
                uint bit = 1u << c.Code;
                pressed = (s->MousePressed & bit) != 0;
                released = (s->MouseReleased & bit) != 0;
                return new Vector2((s->MouseButtons & bit) != 0 ? 1 : 0, 0);
            }
            case Source.GamepadButton:
            {
                uint bit = 1u << c.Code;
                pressed = (s->GamepadPressed & bit) != 0;
                released = (s->GamepadReleased & bit) != 0;
                return new Vector2((s->GamepadButtons & bit) != 0 ? 1 : 0, 0);
            }
            case Source.MouseValue:
                return c.Code switch
                {
                    MouseDelta => new Vector2(s->MouseDeltaX, -s->MouseDeltaY),  // + up, like the sticks
                    MouseDeltaX => new Vector2(s->MouseDeltaX, 0),
                    MouseDeltaY => new Vector2(-s->MouseDeltaY, 0),
                    MouseScroll => new Vector2(s->WheelX, s->Wheel),
                    MouseScrollX => new Vector2(s->WheelX, 0),
                    MouseScrollY => new Vector2(s->Wheel, 0),
                    MousePosition => new Vector2(s->MouseX, s->MouseY),
                    _ => default,
                };
            case Source.GamepadValue:
            {
                float* a = s->GamepadAxes;
                return c.Code switch
                {
                    PadLeftStick => Deadzone(new Vector2(a[0], a[1]), shaping.StickDeadzone),
                    PadLeftStickX => new Vector2(Deadzone(a[0], shaping.StickDeadzone), 0),
                    PadLeftStickY => new Vector2(Deadzone(a[1], shaping.StickDeadzone), 0),
                    PadRightStick => Deadzone(new Vector2(a[2], a[3]), shaping.StickDeadzone),
                    PadRightStickX => new Vector2(Deadzone(a[2], shaping.StickDeadzone), 0),
                    PadRightStickY => new Vector2(Deadzone(a[3], shaping.StickDeadzone), 0),
                    PadLeftTrigger => new Vector2(a[4], 0),
                    PadRightTrigger => new Vector2(a[5], 0),
                    PadDpad => Dpad(s->GamepadButtons),
                    _ => default,
                };
            }
            case Source.Touch:
            {
                if (s->TouchCount == 0) return default;
                NativeTouch* t = NativeInput.Touch(s, 0);  // the primary touch
                return c.Code switch
                {
                    TouchPress => PrimaryPress(t, out pressed, out released),
                    TouchPosition => new Vector2(t->X, t->Y),
                    TouchDelta => new Vector2(t->DeltaX, -t->DeltaY),  // + up, like the sticks and Mouse/Delta
                    _ => default,
                };
            }
        }
        return default;
    }

    private static Vector2 PrimaryPress(NativeTouch* t, out bool pressed, out bool released)
    {
        pressed = (t->Phase & NativeTouch.Began) != 0;
        released = (t->Phase & NativeTouch.Ended) != 0;
        return new Vector2((t->Phase & NativeTouch.Down) != 0 ? 1 : 0, 0);
    }

    private static Vector2 Dpad(uint buttons)
    {
        float Bit(GamepadButton b) => (buttons & (1u << (int)b)) != 0 ? 1 : 0;
        var v = new Vector2(Bit(GamepadButton.DpadRight) - Bit(GamepadButton.DpadLeft), Bit(GamepadButton.DpadUp) - Bit(GamepadButton.DpadDown));
        return v.LengthSquared() > 1 ? Vector2.Normalize(v) : v;
    }

    // Radial dead zone: small movements of a worn stick are ignored, the rest is rescaled to 0..1.
    private static Vector2 Deadzone(Vector2 v, float deadzone)
    {
        float length = v.Length();
        if (length <= deadzone) return default;
        float scaled = Math.Clamp((length - deadzone) / (1 - deadzone), 0, 1);
        return v * (scaled / length);
    }

    private static float Deadzone(float v, float deadzone)
    {
        float length = MathF.Abs(v);
        return length <= deadzone ? 0 : MathF.Sign(v) * Math.Clamp((length - deadzone) / (1 - deadzone), 0, 1);
    }

    /// <summary>The control that went down this frame, as a binding path (keys first), or null.</summary>
    public static string? FirstPressed(NativeInput* s, float stickThreshold = 0.75f)
    {
        for (int i = 0; i < NativeInput.KeyCount; i++)
            if (s->Pressed[i] != 0 && KeyPath(i) is { } key) return key;
        for (int b = 0; b < 5; b++)
            if ((s->MousePressed & (1u << b)) != 0) return "Mouse/" + (MouseButton)b;
        foreach (var c in s_byPath.Values)
            if (c.Source == Source.GamepadButton && (s->GamepadPressed & (1u << c.Code)) != 0) return c.Path;
        float* a = s->GamepadAxes;
        if (MathF.Abs(a[0]) > stickThreshold || MathF.Abs(a[1]) > stickThreshold) return "Gamepad/LeftStick";
        if (MathF.Abs(a[2]) > stickThreshold || MathF.Abs(a[3]) > stickThreshold) return "Gamepad/RightStick";
        if (a[4] > stickThreshold) return "Gamepad/LeftTrigger";
        if (a[5] > stickThreshold) return "Gamepad/RightTrigger";
        if (s->TouchCount > 0 && (NativeInput.Touch(s, 0)->Phase & NativeTouch.Began) != 0) return "Touch/Press";
        return null;
    }
}
