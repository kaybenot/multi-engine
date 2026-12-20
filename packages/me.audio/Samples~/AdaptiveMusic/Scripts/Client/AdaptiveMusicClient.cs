using MultiEngine;

namespace Samples.AdaptiveMusic;

// Adaptive Music - a sample of package me.audio (with me.audio.music for its instruments).
//
// Press Play and click into the Game view. The music (Audio/Events/Samples/AdaptiveMusic/Music.audioevent) is two
// looping sections of four bars: Explore and Combat. C goes to Combat on the next bar line, E back to Explore at the
// end of the section (the event's transitions say how), Up / Down move Intensity (the pad's filter opens with it, the
// lead melody comes in above 0.6, at a bar line), S plays a stinger on the next bar. The console shows the music's
// clock: every bar, and the section when it changes. Open the event in the Audio Designer to see how it is made.
public sealed class AdaptiveMusicClient : ClientSystem
{
    const string MusicPath = "Audio/Events/Samples/AdaptiveMusic/Music.audioevent";
    const string StingerPath = "Audio/Events/Samples/AdaptiveMusic/Stinger.audioevent";

    float _intensity = 0.3f;

    public override void OnStart()
    {
        // the music player: one piece per channel; playing it again while it plays changes nothing
        AudioMusic.Play(Assets.Find(MusicPath), crossfade: 1f);
        Log.Info("[adaptive music] C: combat, E: explore, Up / Down: intensity, S: stinger");
    }

    public override void OnTick(float dt)
    {
        var music = AudioMusic.Current();
        if (!music.IsPlaying || !Input.HasFocus) return;
        if (Input.WasPressed(Key.C)) music.TransitionTo("Combat");           // the event's transition: on the next bar
        if (Input.WasPressed(Key.E)) music.TransitionTo("Explore");          // ... at the end of the section
        if (Input.WasPressed(Key.S)) Audio.PlayStinger(Assets.Find(StingerPath), music, Quantize.Bar);
        float change = (Input.IsDown(Key.Up) ? 1f : 0f) - (Input.IsDown(Key.Down) ? 1f : 0f);
        if (change != 0f)
        {
            _intensity = System.Math.Clamp(_intensity + change * dt * 0.5f, 0f, 1f);
            music.SetParameter("Intensity", _intensity);  // it glides (the parameter's seek speed)
        }
    }

    // The music's clock, on the client's EventBus (heard Latency seconds after AudioTime).
    [Handler]
    void OnBar(in AudioBar e)
    {
        if (e.Instance != AudioMusic.Current().Id) return;  // (a stinger with a tempo has bars of its own)
        var where = AudioMusic.Current().Music;
        Log.Info($"[adaptive music] bar {e.Bar + 1} ({where?.Section}, intensity {_intensity:0.00})");
    }

    [Handler]
    void OnSection(in AudioSectionChanged e)
    {
        if (e.Instance == AudioMusic.Current().Id) Log.Info($"[adaptive music] now: {e.Name}");
    }
}
