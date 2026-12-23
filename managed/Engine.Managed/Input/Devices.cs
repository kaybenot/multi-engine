using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>
/// Keyboard keys, for binding paths (<c>Keyboard/Space</c>) and <see cref="Input.IsDown(Key)"/>.
/// The values are SDL scancodes: physical key positions, so <see cref="W"/> is the key where W is
/// on a US keyboard whatever the layout (WASD stays WASD on AZERTY).
/// </summary>
/// <remarks>
/// <see cref="A"/>–<see cref="Z"/> are the letter keys, <see cref="D0"/>–<see cref="D9"/> the digits
/// of the main row, <see cref="F1"/>–<see cref="F12"/> the function keys and
/// <see cref="Keypad0"/>–<see cref="Keypad9"/> the digits of the numeric keypad.
/// </remarks>
public enum Key
{
#pragma warning disable CS1591 // letters, digits, F-keys and keypad digits explain themselves (see the remarks)
    A = 4, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    D1 = 30, D2, D3, D4, D5, D6, D7, D8, D9, D0,
    F1 = 58, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    Keypad1 = 89, Keypad2, Keypad3, Keypad4, Keypad5, Keypad6, Keypad7, Keypad8, Keypad9, Keypad0,
#pragma warning restore CS1591
    /// <summary>Enter (the main one, not the keypad's).</summary>
    Return = 40,
    /// <summary>Esc.</summary>
    Escape = 41,
    /// <summary>Backspace.</summary>
    Backspace = 42,
    /// <summary>Tab.</summary>
    Tab = 43,
    /// <summary>Space bar.</summary>
    Space = 44,
    /// <summary>The - key of the main row.</summary>
    Minus = 45,
    /// <summary>The = key.</summary>
    Equals = 46,
    /// <summary>The [ key.</summary>
    LeftBracket = 47,
    /// <summary>The ] key.</summary>
    RightBracket = 48,
    /// <summary>The \ key.</summary>
    Backslash = 49,
    /// <summary>The ; key.</summary>
    Semicolon = 51,
    /// <summary>The ' key.</summary>
    Apostrophe = 52,
    /// <summary>The ` key (left of 1; the console key in many games).</summary>
    Backquote = 53,
    /// <summary>The , key.</summary>
    Comma = 54,
    /// <summary>The . key.</summary>
    Period = 55,
    /// <summary>The / key.</summary>
    Slash = 56,
    /// <summary>Caps Lock.</summary>
    CapsLock = 57,
    /// <summary>Print Screen.</summary>
    PrintScreen = 70,
    /// <summary>Scroll Lock.</summary>
    ScrollLock = 71,
    /// <summary>Pause / Break.</summary>
    Pause = 72,
    /// <summary>Insert.</summary>
    Insert = 73,
    /// <summary>Home.</summary>
    Home = 74,
    /// <summary>Page Up.</summary>
    PageUp = 75,
    /// <summary>Delete.</summary>
    Delete = 76,
    /// <summary>End.</summary>
    End = 77,
    /// <summary>Page Down.</summary>
    PageDown = 78,
    /// <summary>Right arrow.</summary>
    Right = 79,
    /// <summary>Left arrow.</summary>
    Left = 80,
    /// <summary>Down arrow.</summary>
    Down = 81,
    /// <summary>Up arrow.</summary>
    Up = 82,
    /// <summary>Num Lock.</summary>
    NumLock = 83,
    /// <summary>/ on the keypad.</summary>
    KeypadDivide = 84,
    /// <summary>* on the keypad.</summary>
    KeypadMultiply = 85,
    /// <summary>- on the keypad.</summary>
    KeypadMinus = 86,
    /// <summary>+ on the keypad.</summary>
    KeypadPlus = 87,
    /// <summary>Enter on the keypad.</summary>
    KeypadEnter = 88,
    /// <summary>. (or ,) on the keypad.</summary>
    KeypadPeriod = 99,
    /// <summary>The context menu key.</summary>
    Menu = 101,
    /// <summary>Left Ctrl.</summary>
    LeftCtrl = 224,
    /// <summary>Left Shift.</summary>
    LeftShift = 225,
    /// <summary>Left Alt.</summary>
    LeftAlt = 226,
    /// <summary>Left Windows key (Cmd on a Mac).</summary>
    LeftMeta = 227,
    /// <summary>Right Ctrl.</summary>
    RightCtrl = 228,
    /// <summary>Right Shift.</summary>
    RightShift = 229,
    /// <summary>Right Alt (AltGr on many European layouts).</summary>
    RightAlt = 230,
    /// <summary>Right Windows key (Cmd on a Mac).</summary>
    RightMeta = 231,
}

/// <summary>Mouse buttons, for binding paths (<c>Mouse/Left</c>) and <see cref="Input.IsDown(MouseButton)"/>.</summary>
public enum MouseButton
{
    /// <summary>The primary (usually left) button.</summary>
    Left = 0,
    /// <summary>The secondary (usually right) button.</summary>
    Right = 1,
    /// <summary>The wheel button.</summary>
    Middle = 2,
    /// <summary>The side button that goes back in a browser (X1).</summary>
    Back = 3,
    /// <summary>The side button that goes forward in a browser (X2).</summary>
    Forward = 4,
}

/// <summary>
/// Gamepad buttons by position, for binding paths (<c>Gamepad/South</c>) and <see cref="Input.IsDown(GamepadButton)"/>.
/// South is A on an Xbox pad and Cross on a PlayStation pad, East is B / Circle, West X / Square, North Y / Triangle.
/// </summary>
public enum GamepadButton
{
    /// <summary>The bottom face button: A (Xbox), Cross (PlayStation), B (Nintendo).</summary>
    South = 0,
    /// <summary>The right face button: B (Xbox), Circle (PlayStation), A (Nintendo).</summary>
    East = 1,
    /// <summary>The left face button: X (Xbox), Square (PlayStation), Y (Nintendo).</summary>
    West = 2,
    /// <summary>The top face button: Y (Xbox), Triangle (PlayStation), X (Nintendo).</summary>
    North = 3,
    /// <summary>Back / View / Share / Select.</summary>
    Back = 4,
    /// <summary>The logo button (Guide / PS / Home).</summary>
    Guide = 5,
    /// <summary>Start / Menu / Options.</summary>
    Start = 6,
    /// <summary>Pressing the left stick in.</summary>
    LeftStick = 7,
    /// <summary>Pressing the right stick in.</summary>
    RightStick = 8,
    /// <summary>Left bumper (LB / L1).</summary>
    LeftShoulder = 9,
    /// <summary>Right bumper (RB / R1).</summary>
    RightShoulder = 10,
    /// <summary>D-pad up.</summary>
    DpadUp = 11,
    /// <summary>D-pad down.</summary>
    DpadDown = 12,
    /// <summary>D-pad left.</summary>
    DpadLeft = 13,
    /// <summary>D-pad right.</summary>
    DpadRight = 14,
}

/// <summary>What the cursor does while the game has the keyboard and mouse (<see cref="Input.CursorMode"/>).</summary>
public enum CursorMode
{
    /// <summary>Visible and free: it can leave the view (menus, an inventory).</summary>
    Free = 0,
    /// <summary>
    /// Hidden and held in place: the mouse only gives <see cref="Input.MouseDelta"/> (mouse look) and the
    /// game's UI gets no pointer. When the lock ends the cursor comes back in the middle of the view.
    /// </summary>
    Locked = 1,
    /// <summary>Visible, but it cannot leave the view (a strategy game's edge scrolling, a windowed game on two screens).</summary>
    Confined = 2,
}

/// <summary>The family of a gamepad (<see cref="GamepadState.Type"/>): which button prompts to show.</summary>
public enum GamepadType
{
    /// <summary>Not known (or no gamepad): show generic prompts.</summary>
    Unknown = 0,
    /// <summary>A generic gamepad with the Xbox layout.</summary>
    Standard = 1,
    /// <summary>Xbox 360, One or Series: A B X Y.</summary>
    Xbox = 2,
    /// <summary>DualShock or DualSense: Cross, Circle, Square, Triangle.</summary>
    PlayStation = 3,
    /// <summary>A Nintendo controller: South is B and East is A.</summary>
    Nintendo = 4,
}

/// <summary>What a player plays with (<see cref="Input.LastDevice"/>): which button prompts and controls to show.</summary>
public enum InputDeviceKind
{
    /// <summary>The keyboard and mouse.</summary>
    KeyboardAndMouse = 0,
    /// <summary>A gamepad.</summary>
    Gamepad = 1,
    /// <summary>A touch screen.</summary>
    Touch = 2,
}

/// <summary>Where a finger is in its touch (<see cref="Touch.Phase"/>).</summary>
public enum TouchPhase
{
    /// <summary>It touched the screen this frame.</summary>
    Began,
    /// <summary>It is on the screen and moved this frame.</summary>
    Moved,
    /// <summary>It is on the screen and did not move this frame.</summary>
    Stationary,
    /// <summary>It left the screen this frame (or the system canceled the touch, e.g. a notification came over it).</summary>
    Ended,
}

/// <summary>A finger on a touch screen (<see cref="Input.Touches"/>).</summary>
/// <param name="Id">The same number while the finger stays on the screen (never 0).</param>
/// <param name="Phase">Began, moved, stationary or ended this frame.</param>
/// <param name="Position">Where it is, in pixels from the view's top-left corner (the units of <see cref="Input.MousePosition"/>).</param>
/// <param name="Delta">How far it moved this frame, in pixels (X right, Y down).</param>
/// <param name="Pressure">0..1; 1 on screens that cannot tell.</param>
public readonly record struct Touch(int Id, TouchPhase Phase, Vector2 Position, Vector2 Delta, float Pressure)
{
    /// <summary>True while the finger is on the screen (every phase but <see cref="TouchPhase.Ended"/>).</summary>
    public bool IsDown => Phase != TouchPhase.Ended;
}

/// <summary>
/// One gamepad (<see cref="Input.Gamepad(int)"/>): its buttons, sticks and triggers, read directly. Gamepads keep their
/// slot while they stay connected, so slot <c>i</c> is local player <c>i</c>'s gamepad in a split screen game
/// (<see cref="Input.Player(int)"/> reads actions from it). Without focus everything reads as zero.
/// </summary>
public readonly unsafe struct GamepadState
{
    private readonly NativeGamepad* _pad;
    private readonly bool _focused;
    private readonly Input? _input;
    private readonly int _slot;

    internal GamepadState(NativeGamepad* pad, bool focused, Input? input = null, int slot = -1)
    {
        _pad = pad;
        _focused = focused;
        _input = input;
        _slot = slot;
    }

    /// <summary>True while a gamepad is in this slot.</summary>
    public bool Connected => _pad != null && _pad->Connected != 0;

    /// <summary>Its family, for button prompts.</summary>
    public GamepadType Type => _pad != null ? (GamepadType)_pad->Type : GamepadType.Unknown;

    /// <summary>True while the button is held down.</summary>
    /// <param name="button">Which button.</param>
    public bool IsDown(GamepadButton button) => _focused && _pad != null && (_pad->Buttons & (1u << (int)button)) != 0;

    /// <summary>True only in the frame the button went down.</summary>
    /// <param name="button">Which button.</param>
    public bool WasPressed(GamepadButton button) => _focused && _pad != null && (_pad->Pressed & (1u << (int)button)) != 0;

    /// <summary>True only in the frame the button went up.</summary>
    /// <param name="button">Which button.</param>
    public bool WasReleased(GamepadButton button) => _focused && _pad != null && (_pad->Released & (1u << (int)button)) != 0;

    /// <summary>The left stick, -1..1 on each axis (+Y up), without a dead zone.</summary>
    public Vector2 LeftStick => Axes(0, 1);

    /// <summary>The right stick, -1..1 on each axis (+Y up), without a dead zone.</summary>
    public Vector2 RightStick => Axes(2, 3);

    /// <summary>The left trigger, 0..1.</summary>
    public float LeftTrigger => _focused && _pad != null ? _pad->Axes[4] : 0;

    /// <summary>The right trigger, 0..1.</summary>
    public float RightTrigger => _focused && _pad != null ? _pad->Axes[5] : 0;

    /// <summary>True when any button went down this frame ("press any button to join").</summary>
    public bool AnyPressed => _focused && _pad != null && _pad->Pressed != 0;

    /// <summary>True when the gamepad has motors to rumble with (<see cref="Rumble"/>).</summary>
    public bool HasRumble => _pad != null && (_pad->Features & NativeGamepad.HasRumble) != 0;

    /// <summary>True when its triggers have motors of their own (Xbox One and later, <see cref="RumbleTriggers"/>).</summary>
    public bool HasTriggerRumble => _pad != null && (_pad->Features & NativeGamepad.HasTriggerRumble) != 0;

    /// <summary>Rumbles this gamepad (<see cref="Input.Rumble"/> picks the player's).</summary>
    /// <param name="low">The heavy motor, a deep shake: 0..1.</param>
    /// <param name="high">The light motor, a fine buzz: 0..1.</param>
    /// <param name="seconds">How long.</param>
    public void Rumble(float low, float high, float seconds = Input.DefaultRumbleSeconds) => _input?.RumbleSlot(_slot, low, high, 0, 0, seconds);

    /// <summary>Rumbles in the triggers (<see cref="HasTriggerRumble"/>); other gamepads ignore it.</summary>
    /// <param name="left">The left trigger's motor, 0..1.</param>
    /// <param name="right">The right trigger's motor, 0..1.</param>
    /// <param name="seconds">How long.</param>
    public void RumbleTriggers(float left, float right, float seconds = Input.DefaultRumbleSeconds) => _input?.RumbleSlot(_slot, 0, 0, left, right, seconds);

    /// <summary>Stops every rumble of this gamepad.</summary>
    public void StopRumble() => _input?.StopRumbleSlot(_slot);

    private Vector2 Axes(int x, int y) => _focused && _pad != null ? new Vector2(_pad->Axes[x], _pad->Axes[y]) : default;
}

/// <summary>Mirrors me::InputState::Gamepad.</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeGamepad
{
    public const int Size = 68;
    public const int Motors = 4;  // InputRumbleMotor: low, high, left trigger, right trigger
    public const uint HasRumble = 1, HasTriggerRumble = 2;  // InputGamepadFeature bits
    public uint Buttons;
    public uint Pressed;
    public uint Released;
    public fixed float Axes[6];
    public int Connected;
    public int Type;    // a GamepadType
    public uint Id;
    public uint Features;
    public fixed float Rumble[Motors];  // written by Input: the motors this frame
}

/// <summary>Mirrors me::InputState::OnScreenControl: an action held by a control of the game's UI.</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct NativeOnScreenControl
{
    public const int Size = 16;
    public uint Action;  // InputAction.Hash of "Map/Action" or "Action"
    public int Player;   // -1: whoever has the touch screen
    public float X, Y;
}

/// <summary>Mirrors me::InputState::Touch.</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct NativeTouch
{
    public const int Size = 28;
    public const uint Down = 1, Began = 2, Ended = 4, Moved = 8;  // InputTouchPhase bits
    public uint Id;
    public uint Phase;
    public float X, Y;
    public float DeltaX, DeltaY;
    public float Pressure;

    public readonly Touch ToTouch() => new((int)Id,
        (Phase & Ended) != 0 ? TouchPhase.Ended : (Phase & Began) != 0 ? TouchPhase.Began : (Phase & Moved) != 0 ? TouchPhase.Moved : TouchPhase.Stationary,
        new Vector2(X, Y), new Vector2(DeltaX, DeltaY), Pressure);
}

/// <summary>Mirrors me::InputState (core/include/me/core/Input.h) field for field.</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeInput
{
    public const int KeyCount = 512;
    public const int Size = 2240 + MaxGamepads * NativeGamepad.Size + MaxTouches * NativeTouch.Size + 4 + MaxOnScreen * NativeOnScreenControl.Size + 12;  // sizeof(me::InputState)
    public const int MaxGamepads = 16;
    public const int MaxTouches = 32;
    public const int MaxOnScreen = MaxTouches + 1;
    public const int SimulatedSlots = 8;
    public const int SimulatedNameSize = 56;
    public const int SimulatedSlotSize = SimulatedNameSize + 8;  // name, x, y
    public fixed byte Keys[KeyCount];
    public fixed byte Pressed[KeyCount];
    public fixed byte Released[KeyCount];
    public float MouseX;
    public float MouseY;
    public float MouseDeltaX;
    public float MouseDeltaY;
    public float Wheel;
    public float WheelX;
    public uint MouseButtons;
    public uint MousePressed;
    public uint MouseReleased;
    public uint GamepadButtons;
    public uint GamepadPressed;
    public uint GamepadReleased;
    public fixed float GamepadAxes[6];  // left x, left y (+ up), right x, right y (+ up), left trigger, right trigger
    public float ViewWidth;
    public float ViewHeight;
    public int GamepadConnected;
    public int Focused;
    public int CursorMode;              // a CursorMode, written by game code
    public fixed byte Text[64];         // typed this frame (UTF-8), for text fields (package me.ui)
    public uint TextLength;
    public fixed ushort Repeated[8];    // scancodes that auto-repeated this frame
    public uint RepeatedCount;
    public int TextInput;               // 1 while a text field wants typed text
    // Actions held by a tool instead of a device (the editor's play_input over MCP): SimulatedSlots
    // slots of { name[56] "Map/Action" or "Action", zero terminated; float x; float y }.
    public fixed byte Simulated[SimulatedSlots * SimulatedSlotSize];
    public uint SimulatedCount;
    // The mouse (bit 0) / keyboard (bit 1) played by a tool (the editor's play_pointer and ui_interact): their fields
    // count even without focus.
    public uint SimulatedDevices;
    // Gamepads by slot (local players), and fingers on a touch screen.
    public NativeGamepad Gamepad0, Gamepad1, Gamepad2, Gamepad3, Gamepad4, Gamepad5, Gamepad6, Gamepad7,
        Gamepad8, Gamepad9, Gamepad10, Gamepad11, Gamepad12, Gamepad13, Gamepad14, Gamepad15;
    public NativeTouch Touch0, Touch1, Touch2, Touch3, Touch4, Touch5, Touch6, Touch7, Touch8, Touch9, Touch10, Touch11,
        Touch12, Touch13, Touch14, Touch15, Touch16, Touch17, Touch18, Touch19, Touch20, Touch21,
        Touch22, Touch23, Touch24, Touch25, Touch26, Touch27, Touch28, Touch29, Touch30, Touch31;
    public uint TouchCount;
    // Actions held by controls of the game's UI this frame: MaxOnScreen slots of NativeOnScreenControl.
    public fixed uint OnScreenSlots[MaxOnScreen * NativeOnScreenControl.Size / 4];
    public uint OnScreenCount;
    // What the player used last (an InputDeviceKind), and the slot of the gamepad used last.
    public int LastDevice;
    public int LastGamepad;

    public static NativeOnScreenControl* OnScreen(NativeInput* s, int index) => (NativeOnScreenControl*)s->OnScreenSlots + index;

    public static NativeGamepad* Gamepad(NativeInput* s, int slot) => (uint)slot < MaxGamepads ? &s->Gamepad0 + slot : null;

    public static NativeTouch* Touch(NativeInput* s, int index) => (uint)index < MaxTouches ? &s->Touch0 + index : null;

    /// <summary>One slot of <see cref="Simulated"/>: the name (without the terminator) and the value.</summary>
    public readonly ref struct SimulatedSlot
    {
        public readonly ReadOnlySpan<byte> Name;
        public readonly float X, Y;
        public SimulatedSlot(ReadOnlySpan<byte> name, float x, float y)
        {
            Name = name;
            X = x;
            Y = y;
        }
    }

    public static SimulatedSlot Slot(NativeInput* s, int index)
    {
        byte* p = s->Simulated + index * SimulatedSlotSize;
        var name = new ReadOnlySpan<byte>(p, SimulatedNameSize);
        int end = name.IndexOf((byte)0);
        return new SimulatedSlot(end < 0 ? name : name[..end], *(float*)(p + SimulatedNameSize), *(float*)(p + SimulatedNameSize + 4));
    }
}
