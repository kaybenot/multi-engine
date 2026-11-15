using System.Numerics;
using MultiEngine;

namespace MultiEngine.Tests;

// Simulated input (the editor's play_input over MCP writes NativeInput.Simulated): merged with the
// devices, counted without focus, matched by "Map/Action" or "Action", holds and interactions work.
internal static partial class Program
{
    private static unsafe void SetSimulated(ref NativeInput state, params (string Name, float X, float Y)[] slots)
    {
        fixed (NativeInput* s = &state)
        {
            for (int i = 0; i < NativeInput.SimulatedSlots * NativeInput.SimulatedSlotSize; i++) s->Simulated[i] = 0;
            for (int i = 0; i < slots.Length; i++)
            {
                byte* p = s->Simulated + i * NativeInput.SimulatedSlotSize;
                var bytes = System.Text.Encoding.UTF8.GetBytes(slots[i].Name);
                for (int b = 0; b < bytes.Length; b++) p[b] = bytes[b];
                *(float*)(p + NativeInput.SimulatedNameSize) = slots[i].X;
                *(float*)(p + NativeInput.SimulatedNameSize + 4) = slots[i].Y;
            }
            s->SimulatedCount = (uint)slots.Length;
        }
    }

    private static void InputSimulated()
    {
        var rig = new InputRig();
        var jump = rig["Jump"];
        var move = rig["Move"];
        var use = rig["Use"];

        // a press without focus (another client than the one in the Game view)
        SetSimulated(ref rig.State, ("Player/Jump", 1, 0));
        rig.Frame(focused: false);
        Check(jump.Triggered && jump.WasPressed && jump.IsPressed, "simulated press without focus");
        rig.Frame(focused: false);
        Check(!jump.Triggered && jump.IsPressed, "simulated hold: triggered once");
        SetSimulated(ref rig.State);
        rig.Frame(focused: false);
        Check(jump.WasReleased && !jump.IsPressed, "simulated release");

        // the action's own name works too; values for Vector2 actions
        SetSimulated(ref rig.State, ("Move", 0.5f, 1));
        rig.Frame(focused: false);
        Check(move.Vector == new Vector2(0.5f, 1) && move.Triggered, "simulated vector");
        // merged with a device: the stronger one wins
        rig.Key(Key.D, true);
        rig.Frame(focused: true);
        Check(move.Vector == new Vector2(0.5f, 1), "simulated + keyboard: the longer vector");
        rig.Key(Key.D, false);
        SetSimulated(ref rig.State);
        rig.Frame(focused: true);
        Check(move.Vector == Vector2.Zero, "nothing simulated, nothing held");

        // a hold interaction is completed by holding long enough; other maps' actions of the same name are not touched
        SetSimulated(ref rig.State, ("Player/Use", 1, 0));
        float t = 0;
        bool triggered = false;
        while (t < 0.7f)
        {
            rig.Frame(0.1f, focused: false);
            t += 0.1f;
            triggered |= use.Triggered;
            if (t < 0.45f) Check(!use.Triggered, "hold: not before holdTime");
        }
        Check(triggered && use.HoldProgress >= 1f, "simulated hold completes a Hold interaction");
        Check(!rig.Input.Action("UI/Jump").IsPressed, "another map's action of another name stays up");
        SetSimulated(ref rig.State, ("UI/Jump", 1, 0));
        rig.Frame(focused: false);
        Check(rig.Input.Action("UI/Jump").IsPressed && !jump.IsPressed, "Map/Action picks one map");
        SetSimulated(ref rig.State);
        rig.Frame(focused: false);
    }
}
