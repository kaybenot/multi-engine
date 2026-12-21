using System.Numerics;

namespace MultiEngine;

/// <summary>
/// An entity's own values for properties of its <see cref="Model"/>'s material, without a material per entity: team
/// colors, a hit flash, a dissolve amount. Up to four properties, named by their reference ("_BaseColor", as in the
/// shader graph's blackboard); an empty name is an unused slot, a name the material does not have is ignored. Values
/// are written as in .mat files (colors in sRGB). Textures cannot be changed this way. Entities with different values
/// are still drawn together (instancing and GPU culling keep working). Only shader graph materials read them.
/// Mirrors the C++ component (packages/me.rendering/include/me/rendering/RenderComponents.h), same name and layout.
/// </summary>
/// <example><code>
/// var values = new MaterialValues();
/// values.Set("_BaseColor", new Color32(255, 40, 40, 255));
/// World.Add(entity, values);  // or World.Get&lt;MaterialValues&gt;(entity).Set(...) when it has one
/// </code></example>
[Component("MultiEngine.MaterialValues")]
public partial struct MaterialValues : IComponent
{
    /// <summary>Reference of the first property ("_BaseColor"); empty = unused.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Property0;
    /// <summary>Value of <see cref="Property0"/> (x for numbers and booleans, xyzw for vectors, rgba for colors).</summary>
    [Sync(SyncMode.Reliable)] public Vector4 Value0;
    /// <summary>Reference of the second property; empty = unused.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Property1;
    /// <summary>Value of <see cref="Property1"/>.</summary>
    [Sync(SyncMode.Reliable)] public Vector4 Value1;
    /// <summary>Reference of the third property; empty = unused.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Property2;
    /// <summary>Value of <see cref="Property2"/>.</summary>
    [Sync(SyncMode.Reliable)] public Vector4 Value2;
    /// <summary>Reference of the fourth property; empty = unused.</summary>
    [Sync(SyncMode.Reliable)] public FixedString64 Property3;
    /// <summary>Value of <see cref="Property3"/>.</summary>
    [Sync(SyncMode.Reliable)] public Vector4 Value3;

    /// <summary>How many properties one entity can change.</summary>
    public const int Slots = 4;

    /// <summary>Sets a property (the slot that has it, else the first free one). False when all four slots are taken by others.</summary>
    /// <param name="property">The property's reference, e.g. "_BaseColor".</param>
    /// <param name="value">x for numbers and booleans, xyzw for vectors, rgba (sRGB, 0..1) for colors.</param>
    public bool Set(string property, Vector4 value)
    {
        int free = -1;
        for (int i = 0; i < Slots; ++i)
        {
            string name = GetProperty(i);
            if (name == property) { SetSlot(i, property, value); return true; }
            if (free < 0 && name.Length == 0) free = i;
        }
        if (free < 0) return false;
        SetSlot(free, property, value);
        return true;
    }

    /// <summary>Sets a number (or a boolean as 0 / 1).</summary>
    /// <param name="property">The property's reference.</param>
    /// <param name="value">The value.</param>
    public bool Set(string property, float value) => Set(property, new Vector4(value, 0, 0, 0));

    /// <summary>Sets a color property.</summary>
    /// <param name="property">The property's reference, e.g. "_BaseColor".</param>
    /// <param name="color">The color (sRGB, like the color pickers).</param>
    public bool Set(string property, Color32 color) => Set(property, color.ToVector4());

    /// <summary>The value set for a property, if this component sets it.</summary>
    /// <param name="property">The property's reference.</param>
    /// <param name="value">Its value when found.</param>
    public readonly bool TryGet(string property, out Vector4 value)
    {
        for (int i = 0; i < Slots; ++i)
            if (GetProperty(i) == property) { value = GetValue(i); return true; }
        value = default;
        return false;
    }

    /// <summary>Stops changing a property: the material's own value applies again.</summary>
    /// <param name="property">The property's reference.</param>
    public void Clear(string property)
    {
        for (int i = 0; i < Slots; ++i)
            if (GetProperty(i) == property) SetSlot(i, "", Vector4.Zero);
    }

    private readonly string GetProperty(int i) => (i switch { 0 => Property0, 1 => Property1, 2 => Property2, _ => Property3 }).ToString();
    private readonly Vector4 GetValue(int i) => i switch { 0 => Value0, 1 => Value1, 2 => Value2, _ => Value3 };
    private void SetSlot(int i, string property, Vector4 value)
    {
        var name = new FixedString64(property);
        switch (i)
        {
            case 0: Property0 = name; Value0 = value; break;
            case 1: Property1 = name; Value1 = value; break;
            case 2: Property2 = name; Value2 = value; break;
            default: Property3 = name; Value3 = value; break;
        }
    }
}
