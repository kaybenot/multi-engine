using MultiEngine;

namespace Samples.TestDrive;

/// <summary>Client → server: into the car next to me, or out of the one I am in.</summary>
[ServerRpc] public partial record UseCar(bool GetIn);

/// <summary>On a character that sits in a car.</summary>
[Component]
public partial struct InCar : IComponent
{
    /// <summary>The car it drives.</summary>
    [Sync] public EntityId Car;
}

/// <summary>A car that the server drives in circles (no owner: whoever writes the controls on the server drives it).</summary>
[Component]
public partial struct ComputerDriver : IComponent
{
    /// <summary>Speed it holds, m/s.</summary>
    public float Speed;
    /// <summary>How far it turns the wheel, -1 to 1.</summary>
    public float Steer;
}
