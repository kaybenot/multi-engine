using System;
using System.Threading.Tasks;
using MultiEngine;

namespace Samples.LoadingScreens;

// The game's own loading screen: choose LoadingScreen.meui in Project Settings > Player > Loading screen. The engine shows
// it for every change of map. This system gives it a tip, and Rebuild shows it for work without a change of map.
public sealed class LoadingScreenSystem : ClientSystem
{
    static readonly string[] Tips =
    {
        "Doors stay open for the friends behind you.",
        "Rain hides the sound of your steps.",
        "A torch is also a signal.",
    };

    public override void OnStart() => NextTip();

    // the next screen shows another one
    [Handler]
    void OnHidden(in LoadingScreenHidden e) => NextTip();

    static void NextTip() => LoadingScreen.SetVar("tip", Tips[Random.Shared.Next(Tips.Length)]);

    /// <summary>Heavy work behind the screen: "await Rebuild(200)" from any client code.</summary>
    public static Task Rebuild(int pieces) => LoadingScreen.Run("Building the city", async load =>
    {
        for (int i = 0; i < pieces; i++)
        {
            // ... make one piece here: a mesh, a few entities
            load.Progress = (i + 1f) / pieces;
            await Work.Yield();   // the screen keeps moving
        }
    });
}
