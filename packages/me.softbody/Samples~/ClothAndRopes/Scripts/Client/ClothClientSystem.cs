using MultiEngine;

namespace Samples.ClothAndRopes;

// Cloth for looks lives on each client: what pushes it is client code too.
public sealed class ClothClientSystem : ClientSystem
{
    [Handler]
    void OnBlast(Blast blast) => SoftBodies.Push(blast.Center, radius: 6f, speed: 7f);
}
