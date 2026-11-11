namespace MultiEngine;

/// <summary>
/// Values of the parameters of an entity's emitter event ("Speed", "Intensity"). Use
/// <see cref="Audio.SetParameter(EntityId, string, float)"/> rather than the fields: a slot holds the hash of a
/// parameter's name and its value, eight slots per entity. Set them on the server (they replicate:
/// names reliably, values unreliably, since they change all the time) or on a client for its local
/// entities. C++: me::AudioParameters, same name and layout.
/// </summary>
[Component("MultiEngine.AudioParameters")]
public partial struct AudioParameters : IComponent
{
    /// <summary>Slot 0: hash of the parameter's name (0 = free).</summary>
    [Sync(SyncMode.Reliable)] public uint Name0;
    /// <summary>Slot 1: hash of the parameter's name.</summary>
    [Sync(SyncMode.Reliable)] public uint Name1;
    /// <summary>Slot 2: hash of the parameter's name.</summary>
    [Sync(SyncMode.Reliable)] public uint Name2;
    /// <summary>Slot 3: hash of the parameter's name.</summary>
    [Sync(SyncMode.Reliable)] public uint Name3;
    /// <summary>Slot 4: hash of the parameter's name.</summary>
    [Sync(SyncMode.Reliable)] public uint Name4;
    /// <summary>Slot 5: hash of the parameter's name.</summary>
    [Sync(SyncMode.Reliable)] public uint Name5;
    /// <summary>Slot 6: hash of the parameter's name.</summary>
    [Sync(SyncMode.Reliable)] public uint Name6;
    /// <summary>Slot 7: hash of the parameter's name.</summary>
    [Sync(SyncMode.Reliable)] public uint Name7;
    /// <summary>Slot 0: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value0;
    /// <summary>Slot 1: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value1;
    /// <summary>Slot 2: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value2;
    /// <summary>Slot 3: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value3;
    /// <summary>Slot 4: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value4;
    /// <summary>Slot 5: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value5;
    /// <summary>Slot 6: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value6;
    /// <summary>Slot 7: value.</summary>
    [Sync(SyncMode.Unreliable)] public float Value7;

    /// <summary>How many parameters an entity can have.</summary>
    public const int Slots = 8;

    /// <summary>The 32-bit FNV-1a hash of a parameter name (what the slots store; the same as C++ me::audio::parameterHash).</summary>
    /// <param name="name">The parameter's name.</param>
    /// <returns>The hash.</returns>
    public static uint Hash(string name)
    {
        uint h = 2166136261u;
        foreach (byte b in System.Text.Encoding.UTF8.GetBytes(name)) h = (h ^ b) * 16777619u;
        return h;
    }
}
