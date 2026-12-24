using System.Numerics;

namespace MultiEngine;

/// <summary>
/// An entity's own values for properties of its <see cref="Model"/>'s material, without a material per entity: team
/// colors, a hit flash, a dissolve amount, a picture of its own. Up to four properties, named by their reference ("_BaseColor", as in the
/// shader graph's blackboard); an empty name is an unused slot, a name the material does not have is ignored. Values
/// are written as in .mat files (colors in sRGB); a texture property takes a texture or a render texture. Entities with
/// different values are still drawn together (instancing and GPU culling keep working), and so are entities with
/// different textures on the Full tier; on the Compat tier and in browsers every set of textures is a draw of its own.
/// Only shader graph materials read them.
/// Mirrors the C++ component (packages/me.rendering/include/me/rendering/RenderComponents.h), same name and layout.
/// </summary>
/// <example><code>
/// var values = new MaterialValues();
/// values.Set("_BaseColor", new Color32(255, 40, 40, 255));
/// values.Set("_Poster", poster);  // an AssetRef: a texture, or the render texture of a camera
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
    /// <summary>The texture of <see cref="Property0"/> when that is a texture property; none = the material's own.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Texture0;
    /// <summary>The texture of <see cref="Property1"/> when that is a texture property; none = the material's own.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Texture1;
    /// <summary>The texture of <see cref="Property2"/> when that is a texture property; none = the material's own.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Texture2;
    /// <summary>The texture of <see cref="Property3"/> when that is a texture property; none = the material's own.</summary>
    [Sync(SyncMode.Reliable)] public AssetRef Texture3;

    /// <summary>How many properties one entity can change.</summary>
    public const int Slots = 4;

    /// <summary>Sets a property (the slot that has it, else the first free one). False when all four slots are taken by others.</summary>
    /// <param name="property">The property's reference, e.g. "_BaseColor".</param>
    /// <param name="value">x for numbers and booleans, xyzw for vectors, rgba (sRGB, 0..1) for colors.</param>
    public bool Set(string property, Vector4 value) => Set(property, value, AssetRef.None);

    /// <summary>Sets a texture property. A texture that is still being loaded shows once it is there; until then the entity keeps the material's own.</summary>
    /// <param name="property">The property's reference, e.g. "_BaseMap".</param>
    /// <param name="texture">A texture or a render texture; <see cref="AssetRef.None"/> = the material's own.</param>
    public bool Set(string property, AssetRef texture) => Set(property, Vector4.Zero, texture);

    private bool Set(string property, Vector4 value, AssetRef texture)
    {
        int free = -1;
        for (int i = 0; i < Slots; ++i)
        {
            string name = GetProperty(i);
            if (name == property) { SetSlot(i, property, value, texture); return true; }
            if (free < 0 && name.Length == 0) free = i;
        }
        if (free < 0) return false;
        SetSlot(free, property, value, texture);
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

    /// <summary>The texture set for a property, if this component sets one.</summary>
    /// <param name="property">The property's reference.</param>
    /// <param name="texture">Its texture when found.</param>
    public readonly bool TryGet(string property, out AssetRef texture)
    {
        for (int i = 0; i < Slots; ++i)
            if (GetProperty(i) == property) { texture = GetTexture(i); return texture.IsValid; }
        texture = default;
        return false;
    }

    /// <summary>Stops changing a property: the material's own value applies again.</summary>
    /// <param name="property">The property's reference.</param>
    public void Clear(string property)
    {
        for (int i = 0; i < Slots; ++i)
            if (GetProperty(i) == property) SetSlot(i, "", Vector4.Zero, AssetRef.None);
    }

    private readonly string GetProperty(int i) => (i switch { 0 => Property0, 1 => Property1, 2 => Property2, _ => Property3 }).ToString();
    private readonly Vector4 GetValue(int i) => i switch { 0 => Value0, 1 => Value1, 2 => Value2, _ => Value3 };
    private readonly AssetRef GetTexture(int i) => i switch { 0 => Texture0, 1 => Texture1, 2 => Texture2, _ => Texture3 };
    private void SetSlot(int i, string property, Vector4 value, AssetRef texture)
    {
        var name = new FixedString64(property);
        switch (i)
        {
            case 0: Property0 = name; Value0 = value; Texture0 = texture; break;
            case 1: Property1 = name; Value1 = value; Texture1 = texture; break;
            case 2: Property2 = name; Value2 = value; Texture2 = texture; break;
            default: Property3 = name; Value3 = value; Texture3 = texture; break;
        }
    }
}
