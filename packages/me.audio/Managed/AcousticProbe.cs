namespace MultiEngine;

/// <summary>
/// An acoustic probe placed by hand, at the entity's position: baked with the <see cref="AcousticProbes"/> volumes it is
/// inside of. For places where a grid over the floors does not do (a window, a balcony, the middle of a high hall) and
/// for rooms that need no more than one or two probes. Only the editor's Bake reads it: it is never replicated, and
/// changing it in a game does nothing. C++: me::AcousticProbe, same name and layout.
/// </summary>
[Component("MultiEngine.AcousticProbe")]
public partial struct AcousticProbe : IComponent
{
    /// <summary>The probe is used where the listener (for paths also the sound) is nearer to it than this, in meters.</summary>
    public float Radius;

    /// <summary>A probe that reaches 5 meters.</summary>
    public AcousticProbe() => Radius = 5;
}
