using System.Numerics;
using System.Runtime.InteropServices;
using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>Keyboard keys (values are SDL scancodes, i.e. physical key positions).</summary>
public enum Key
{
    A = 4, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    D1 = 30, D2, D3, D4, D5, D6, D7, D8, D9, D0,
    Return = 40, Escape = 41, Backspace = 42, Tab = 43, Space = 44,
    F1 = 58, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    Right = 79, Left = 80, Down = 81, Up = 82,
    LeftCtrl = 224, LeftShift = 225, LeftAlt = 226, RightCtrl = 228, RightShift = 229, RightAlt = 230,
}

public enum MouseButton { Left = 0, Right = 1, Middle = 2 }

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

    public bool HasFocus => State->Focused != 0;
    public bool IsDown(Key key) => (uint)key < NativeInput.KeyCount && State->Keys[(int)key] != 0;
    /// <summary>True only in the frame the key went down.</summary>
    public bool WasPressed(Key key) => (uint)key < NativeInput.KeyCount && State->Pressed[(int)key] != 0;
    public bool IsDown(MouseButton button) => (State->MouseButtons & (1u << (int)button)) != 0;
    public bool WasPressed(MouseButton button) => (State->MousePressed & (1u << (int)button)) != 0;
    public Vector2 MouseDelta => new(State->MouseDeltaX, State->MouseDeltaY);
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
