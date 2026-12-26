using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>The hashed names of a <see cref="BlendShapes"/> component; 0 is a free slot.</summary>
[InlineArray(BlendShapes.Capacity)]
public struct BlendShapeNames
{
    private uint _first;
}

/// <summary>The weights of a <see cref="BlendShapes"/> component, in the order of its names.</summary>
[InlineArray(BlendShapes.Capacity)]
public struct BlendShapeValues
{
    private float _first;
}

/// <summary>
/// How far a model's blend shapes (morph targets) are blended in, by name: a face of a character creator, a closed fist, a dent.
/// It is part of the entity: saved in scenes and prefabs, set in the inspector, and sent to every player when the server changes it.
/// Names the model does not have are ignored, so the same weights fit different heads.
/// </summary>
/// <remarks>
/// For what only the player's own computer has to know (lip-sync, blinking) use <see cref="BlendShapeWeights"/>: nothing is sent, and
/// there is no limit of <see cref="Capacity"/> shapes. Clips move shapes by themselves, over these weights.
/// </remarks>
/// <example>
/// <code>
/// // server: the face the player chose, the same for everyone
/// var face = new BlendShapes();
/// face.Set("noseWide", 0.7f);
/// face.Set("jawNarrow", 0.3f);
/// World.Add(character, face);
/// </code>
/// </example>
[Component("MultiEngine.BlendShapes")]
public partial struct BlendShapes : IComponent
{
    /// <summary>How many shapes one component can set. <see cref="BlendShapeWeights"/> has no limit.</summary>
    public const int Capacity = 128;

    /// <summary>Which shapes: hashes of their names (<see cref="Hash"/>).</summary>
    public BlendShapeNames Names;
    /// <summary>Their weights; 0 is the plain model, 1 the whole shape. Below 0 and above 1 are allowed.</summary>
    public BlendShapeValues Weights;

    /// <summary>The number a shape's name is stored and sent as.</summary>
    /// <param name="shape">The shape's name in the model file.</param>
    public static uint Hash(string shape)
    {
        ArgumentNullException.ThrowIfNull(shape);
        uint hash = 2166136261;
        Span<byte> utf8 = stackalloc byte[256];
        if (Encoding.UTF8.TryGetBytes(shape, utf8, out int length)) utf8 = utf8[..length];
        else utf8 = Encoding.UTF8.GetBytes(shape);
        foreach (byte b in utf8) hash = (hash ^ b) * 16777619;
        return hash;
    }

    /// <summary>Sets a shape's weight.</summary>
    /// <param name="shape">The shape's name in the model file.</param>
    /// <param name="weight">0 = not at all, 1 = the whole shape.</param>
    /// <returns>False when the component already sets <see cref="Capacity"/> other shapes.</returns>
    public bool Set(string shape, float weight)
    {
        uint hash = Hash(shape);
        int free = -1;
        for (int i = 0; i < Capacity; i++)
        {
            if (Names[i] == hash)
            {
                Weights[i] = weight;
                return true;
            }
            if (free < 0 && Names[i] == 0) free = i;
        }
        if (free < 0) return false;
        Names[free] = hash;
        Weights[free] = weight;
        return true;
    }

    /// <summary>The weight this component gives a shape.</summary>
    /// <param name="shape">The shape's name in the model file.</param>
    /// <param name="weight">Its weight; 0 when the component does not set it.</param>
    /// <returns>Whether the component sets the shape.</returns>
    public readonly bool TryGet(string shape, out float weight)
    {
        uint hash = Hash(shape);
        for (int i = 0; i < Capacity; i++)
            if (Names[i] == hash)
            {
                weight = Weights[i];
                return true;
            }
        weight = 0;
        return false;
    }

    /// <summary>Stops setting a shape: it goes back to its weight in the model file.</summary>
    /// <param name="shape">The shape's name in the model file.</param>
    public void Clear(string shape)
    {
        uint hash = Hash(shape);
        for (int i = 0; i < Capacity; i++)
            if (Names[i] == hash)
            {
                Names[i] = 0;
                Weights[i] = 0;
            }
    }
}

/// <summary>
/// Weights of blend shapes that this player's game sets for itself: lip-sync, blinking, a face that follows the camera. They win over
/// clips and over the entity's <see cref="BlendShapes"/>, need no component, and are never sent. Client only; on a server the calls do nothing.
/// </summary>
/// <example>
/// <code>
/// // client: the mouth follows the voice
/// BlendShapeWeights.Set(speaker, "jawOpen", loudness);
/// if (loudness == 0) BlendShapeWeights.Clear(speaker, "jawOpen");   // back to what clips and the component say
/// </code>
/// </example>
public static unsafe class BlendShapeWeights
{
    [DllImport("me.rendering", EntryPoint = "meBlendShapeSet")]
    private static extern void NativeSet(void* host, uint entity, uint shape, float weight);

    [DllImport("me.rendering", EntryPoint = "meBlendShapeClear")]
    private static extern void NativeClear(void* host, uint entity, uint shape);

    [DllImport("me.rendering", EntryPoint = "meBlendShapeGet")]
    private static extern float NativeGet(void* host, uint entity, uint shape);

    [DllImport("me.rendering", EntryPoint = "meBlendShapeCount")]
    private static extern int NativeCount(void* host, uint entity);

    [DllImport("me.rendering", EntryPoint = "meBlendShapeName")]
    private static extern int NativeName(void* host, uint entity, int index, byte* text, int size);

    private static void* Host => (void*)CurrentWorld.NativeHost;
    private static bool OnClient => CurrentWorld.Exists && !CurrentWorld.IsServer;

    /// <summary>Holds a shape at a weight until it is set again or cleared.</summary>
    /// <param name="entity">The entity with the <see cref="Model"/>.</param>
    /// <param name="shape">The shape's name in the model file.</param>
    /// <param name="weight">0 = not at all, 1 = the whole shape.</param>
    public static void Set(EntityId entity, string shape, float weight) => Set(entity, BlendShapes.Hash(shape), weight);

    /// <summary>The same with a name hashed once (<see cref="BlendShapes.Hash"/>), for what is set every frame.</summary>
    /// <param name="entity">The entity with the <see cref="Model"/>.</param>
    /// <param name="shape">The hash of the shape's name.</param>
    /// <param name="weight">0 = not at all, 1 = the whole shape.</param>
    public static void Set(EntityId entity, uint shape, float weight)
    {
        if (OnClient) NativeSet(Host, entity.Value, shape, weight);
    }

    /// <summary>The weight a shape is drawn with now, whoever set it: this class, a clip, the component or the model file.</summary>
    /// <param name="entity">The entity with the <see cref="Model"/>.</param>
    /// <param name="shape">The shape's name in the model file.</param>
    public static float Get(EntityId entity, string shape) =>
        OnClient ? NativeGet(Host, entity.Value, BlendShapes.Hash(shape)) : 0;

    /// <summary>Lets go of a shape: clips and the component decide again.</summary>
    /// <param name="entity">The entity with the <see cref="Model"/>.</param>
    /// <param name="shape">The shape's name in the model file.</param>
    public static void Clear(EntityId entity, string shape)
    {
        if (OnClient) NativeClear(Host, entity.Value, BlendShapes.Hash(shape));
    }

    /// <summary>Lets go of every shape of an entity.</summary>
    /// <param name="entity">The entity with the <see cref="Model"/>.</param>
    public static void ClearAll(EntityId entity)
    {
        if (OnClient) NativeClear(Host, entity.Value, 0);
    }

    /// <summary>The names of the shapes of the entity's model; empty while the model is still being loaded and when it has none.</summary>
    /// <param name="entity">The entity with the <see cref="Model"/>.</param>
    public static string[] Names(EntityId entity)
    {
        if (!OnClient) return [];
        int count = NativeCount(Host, entity.Value);
        if (count <= 0) return [];
        var names = new string[count];
        byte* text = stackalloc byte[512];
        for (int i = 0; i < count; i++)
        {
            int length = NativeName(Host, entity.Value, i, text, 512);
            names[i] = Encoding.UTF8.GetString(text, Math.Clamp(length, 0, 512));
        }
        return names;
    }
}
