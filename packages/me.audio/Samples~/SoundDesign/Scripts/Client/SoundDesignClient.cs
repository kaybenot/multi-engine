using System.Numerics;
using MultiEngine;

namespace Samples.SoundDesign;

// Sound Design - a sample of package me.audio: three events made only in the Audio Designer.
//
// Press Play and click into the Game view (the listener is the camera).
//   - Engine (Audio/Events/Samples/SoundDesign/Engine.audioevent): a one-second loop whose pitch follows the Rpm
//     parameter (a curve), whose volume, brightness and drive follow Load, with a little random wobble (an LFO of
//     random steps). It drives around in a circle 15 m wide; hold W to rev it up.
//   - Footsteps: four takes, shuffled, each a little louder or quieter and higher or lower (F walks past).
//   - Shot: a crack and a boom with a reverb tail on its track; G fires 10 m away, H 80 m away.
// Every event has a low-pass on its chain that closes with the built-in Distance parameter: far things lose their
// highs, as they do outdoors. Open the events in the Audio Designer (Modulation tab) to see the curves.
public sealed class SoundDesignClient : ClientSystem
{
    const string Folder = "Audio/Events/Samples/SoundDesign/";

    AudioInstance _engine;
    float _angle, _rpm = 1000f, _stepTimer = -1f;
    int _steps;

    public override void OnStart()
    {
        _engine = Audio.PlayOneShot(Assets.Find(Folder + "Engine.audioevent"), EnginePosition());
        Log.Info("[sound design] W: rev the engine, F: footsteps, G: a shot nearby, H: a shot far away");
    }

    public override void OnTick(float dt)
    {
        // the engine drives in a circle; its revs follow the throttle
        _angle += dt * 0.6f;
        bool throttle = Input.HasFocus && Input.IsDown(Key.W);
        _rpm += ((throttle ? 5200f : 1000f) - _rpm) * System.Math.Min(1f, dt * (throttle ? 1.5f : 0.8f));
        if (_engine.IsPlaying)
        {
            _engine.SetPosition(EnginePosition());
            _engine.SetParameter("Rpm", _rpm);
            _engine.SetParameter("Load", throttle ? 1f : 0.2f);
        }
        if (!Input.HasFocus) return;
        // footsteps: eight steps walking past, two a second
        if (Input.WasPressed(Key.F)) (_stepTimer, _steps) = (0f, 0);
        if (_stepTimer >= 0f && (_stepTimer -= dt) <= 0f)
        {
            Audio.PlayOneShot(Assets.Find(Folder + "Footsteps.audioevent"), new Vector3(-4f + _steps, 0f, -3f));
            _stepTimer = ++_steps < 8 ? 0.5f : -1f;
        }
        if (Input.WasPressed(Key.G)) Audio.PlayOneShot(Assets.Find(Folder + "Shot.audioevent"), new Vector3(6f, 1f, -8f));
        if (Input.WasPressed(Key.H)) Audio.PlayOneShot(Assets.Find(Folder + "Shot.audioevent"), new Vector3(-40f, 1f, -70f));
    }

    Vector3 EnginePosition() => new(System.MathF.Cos(_angle) * 15f, 0f, -20f + System.MathF.Sin(_angle) * 15f);
}
