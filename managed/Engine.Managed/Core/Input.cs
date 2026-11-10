using System.Numerics;
using System.Runtime.InteropServices;
using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>
/// Keyboard keys for <see cref="Input.IsDown(Key)"/> and <see cref="Input.WasPressed(Key)"/>.
/// The values are SDL scancodes: physical key positions, so <see cref="W"/> is the key where W is
/// on a US keyboard whatever the layout (WASD stays WASD on AZERTY).
/// </summary>
/// <remarks>
/// <see cref="A"/>–<see cref="Z"/> are the letter keys, <see cref="D0"/>–<see cref="D9"/> the digits
/// of the main row and <see cref="F1"/>–<see cref="F12"/> the function keys.
/// </remarks>
public enum Key
{
#pragma warning disable CS1591 // letters, digits and F-keys explain themselves (see the remarks)
    A = 4, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    D1 = 30, D2, D3, D4, D5, D6, D7, D8, D9, D0,
    F1 = 58, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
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
    /// <summary>Right arrow.</summary>
    Right = 79,
    /// <summary>Left arrow.</summary>
    Left = 80,
    /// <summary>Down arrow.</summary>
    Down = 81,
    /// <summary>Up arrow.</summary>
    Up = 82,
    /// <summary>Left Ctrl.</summary>
    LeftCtrl = 224,
    /// <summary>Left Shift.</summary>
    LeftShift = 225,
    /// <summary>Left Alt.</summary>
    LeftAlt = 226,
    /// <summary>Right Ctrl.</summary>
    RightCtrl = 228,
    /// <summary>Right Shift.</summary>
    RightShift = 229,
    /// <summary>Right Alt (AltGr on many European layouts).</summary>
    RightAlt = 230,
}

/// <summary>Mouse buttons for <see cref="Input.IsDown(MouseButton)"/> and <see cref="Input.WasPressed(MouseButton)"/>.</summary>
public enum MouseButton
{
    /// <summary>The primary (usually left) button.</summary>
    Left = 0,
    /// <summary>The secondary (usually right) button.</summary>
    Right = 1,
    /// <summary>The wheel button.</summary>
    Middle = 2,
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeInput  // mirrors me::InputState (engine/include/me/core/Input.h)
{
    public const int KeyCount = 512;
    public fixed byte Keys[KeyCount];
    public fixed byte Pressed[KeyCount];
    public float MouseDeltaX;
    public float MouseDeltaY;
    public float Wheel;
    public uint MouseButtons;
    public uint MousePressed;
    public float CameraYaw;
    public int Focused;
}

/// <summary>
/// Input of this client's player: the game window, or the editor view while you control a
/// player in play mode. All zero when this client has no focus — so a client system can read
/// it every frame without checking anything.
/// </summary>
public sealed unsafe class Input
{
    private readonly void* _client;

    internal Input(void* client) { _client = client; }

    private NativeInput* State => (NativeInput*)Native.Api->ClientInput(_client);

    /// <summary>
    /// True while this client's window (or, in play mode, the editor view controlling this
    /// client) has the keyboard and mouse. Without focus every other member reads as zero.
    /// </summary>
    public bool HasFocus => State->Focused != 0;

    /// <summary>True while the key is held down.</summary>
    /// <param name="key">The physical key.</param>
    /// <example>
    /// <code>
    /// if (Input.IsDown(Key.LeftShift)) speed *= 2;
    /// </code>
    /// </example>
    public bool IsDown(Key key) => (uint)key < NativeInput.KeyCount && State->Keys[(int)key] != 0;

    /// <summary>True only in the frame the key went down (one action per press: jump, open a menu).</summary>
    /// <param name="key">The physical key.</param>
    /// <example>
    /// <code>
    /// if (Input.WasPressed(Key.E)) Net.Send(new Interact(target));
    /// </code>
    /// </example>
    public bool WasPressed(Key key) => (uint)key < NativeInput.KeyCount && State->Pressed[(int)key] != 0;

    /// <summary>True while the mouse button is held down.</summary>
    /// <param name="button">Which button.</param>
    public bool IsDown(MouseButton button) => (State->MouseButtons & (1u << (int)button)) != 0;

    /// <summary>True only in the frame the mouse button went down.</summary>
    /// <param name="button">Which button.</param>
    public bool WasPressed(MouseButton button) => (State->MousePressed & (1u << (int)button)) != 0;

    /// <summary>How far the mouse moved since the last frame, in pixels (X right, Y down).</summary>
    public Vector2 MouseDelta => new(State->MouseDeltaX, State->MouseDeltaY);

    /// <summary>Mouse wheel movement since the last frame: positive away from the user (scroll up), negative towards.</summary>
    public float Wheel => State->Wheel;
    /// <summary>Heading of the camera in radians (0 = looking towards -Z), for camera-relative movement.</summary>
    public float CameraYaw => State->CameraYaw;

    /// <summary>
    /// WASD / arrow keys as a world direction on the ground (XZ), relative to the camera,
    /// length 0 or 1.
    /// </summary>
    public Vector3 MoveDirection()
    {
        float forward = (IsDown(Key.W) || IsDown(Key.Up) ? 1 : 0) - (IsDown(Key.S) || IsDown(Key.Down) ? 1 : 0);
        float right = (IsDown(Key.D) || IsDown(Key.Right) ? 1 : 0) - (IsDown(Key.A) || IsDown(Key.Left) ? 1 : 0);
        if (forward == 0 && right == 0) return Vector3.Zero;
        float yaw = CameraYaw;
        var f = new Vector3(-MathF.Sin(yaw), 0, -MathF.Cos(yaw));
        var r = new Vector3(MathF.Cos(yaw), 0, -MathF.Sin(yaw));
        return Vector3.Normalize(f * forward + r * right);
    }
}
