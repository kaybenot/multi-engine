using System.Numerics;

namespace MultiEngine;

/// <summary>
/// Keeps an entity at a fixed place relative to another one: a weapon in a hand, the wheels of a
/// vehicle, the parts of a building. Built into the engine (C++: me::Attachment, same name and layout).
/// </summary>
/// <remarks>
/// There is no transform hierarchy: after the simulation the server writes the entity's
/// <see cref="Transform"/> from its parent's, and clients draw it from the parent's interpolated
/// transform, so the two never drift apart. What a client made itself gets its Transform from there
/// too, every frame. Scale is not inherited. Set <see cref="Bone"/> to follow a
/// bone of the parent's skeleton instead (clients only, with package me.animation; the server uses the
/// parent's Transform). In the editor, drag an entity onto another one in the Hierarchy to attach it.
/// A prefab can hold several entities attached to its first one: World.Instantiate creates them all.
/// </remarks>
/// <example>
/// <code>
/// var sword = World.Instantiate(swordPrefab, Vector3.Zero);
/// World.Add(sword, new Attachment(hero, new Vector3(0.3f, 1.2f, -0.2f)) { Bone = new FixedString64("RightHand") });
/// </code>
/// </example>
[Component("MultiEngine.Attachment")]
public partial struct Attachment : IComponent
{
    /// <summary>The entity it follows.</summary>
    [Sync(SyncMode.Reliable)]
    public EntityId Parent;

    /// <summary>Its place in the parent's (or the bone's) space, in meters.</summary>
    [Sync(SyncMode.Reliable)]
    public Vector3 LocalPosition;

    /// <summary>Its rotation relative to the parent (or the bone).</summary>
    [Sync(SyncMode.Reliable)]
    public Quaternion LocalRotation;

    /// <summary>A bone of the parent's skeleton to follow (empty: the parent itself).</summary>
    [Sync(SyncMode.Reliable)]
    public FixedString64 Bone;

    /// <summary>Not attached to anything yet; no offset.</summary>
    public Attachment()
    {
        Parent = default;
        LocalPosition = default;
        LocalRotation = Quaternion.Identity;
        Bone = default;
    }

    /// <summary>Follows <paramref name="parent"/> at an offset.</summary>
    /// <param name="parent">The entity to follow.</param>
    /// <param name="localPosition">The offset in the parent's space.</param>
    /// <param name="localRotation">The rotation relative to the parent (identity when omitted).</param>
    public Attachment(EntityId parent, Vector3 localPosition, Quaternion? localRotation = null)
    {
        Parent = parent;
        LocalPosition = localPosition;
        LocalRotation = localRotation ?? Quaternion.Identity;
        Bone = default;
    }

    /// <summary>The attachment that keeps an entity where it is now relative to its parent.</summary>
    /// <param name="parent">The entity to follow.</param>
    /// <param name="parentTransform">The parent's transform.</param>
    /// <param name="child">The transform of the entity being attached.</param>
    /// <returns>An attachment with the offset that leaves the child in place.</returns>
    public static Attachment KeepingPlace(EntityId parent, in Transform parentTransform, in Transform child)
    {
        Quaternion inverse = Quaternion.Inverse(Quaternion.Normalize(parentTransform.Rotation));
        return new Attachment(parent, Vector3.Transform(child.Position - parentTransform.Position, inverse),
                              Quaternion.Normalize(inverse * child.Rotation));
    }

    /// <summary>Where this attachment puts its entity, given where the parent is (scale is not inherited).</summary>
    /// <param name="parentTransform">The parent's (or the bone's) transform.</param>
    /// <param name="own">The entity's transform (its scale is kept).</param>
    /// <returns>The entity's transform.</returns>
    public readonly Transform Place(in Transform parentTransform, in Transform own)
    {
        Transform t = own;
        t.Position = parentTransform.Position + Vector3.Transform(LocalPosition, parentTransform.Rotation);
        t.Rotation = Quaternion.Normalize(parentTransform.Rotation * LocalRotation);
        return t;
    }
}
