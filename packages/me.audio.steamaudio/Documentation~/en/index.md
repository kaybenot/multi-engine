# Audio: Steam Audio

Valve's [Steam Audio](https://valvesoftware.github.io/steam-audio/) (Apache-2.0) as the spatializer of the `me.audio` package, like a spatializer plug-in of FMOD or Unity. Every event with *3D sound* on goes through Steam Audio's effects:

| Effect | What it does | Event setting |
|---|---|---|
| direct | distance attenuation (the event's curve), air absorption (far sounds lose their highs) | *Min / Max distance*, *Rolloff*, *Air absorption* |
| binaural | HRTF: sounds above, below and behind you on headphones | *HRTF (headphones)* |
| panning | stereo speaker panning | *HRTF* off |

The event's spatial blend (0..1) fades between the sound as recorded and fully 3D.

Without this package (or when Steam Audio cannot start), `me.audio` uses its built-in panner: left/right and distance, no HRTF.

## Settings

Project Settings → Audio (saved in `Audio/audio.project.json`, key `spatializer`):

- **HRTF (SOFA file)**: `default` is Steam Audio's own. You can also give a `.sofa` file under `Audio/` (e.g. `Acoustics/HRTF/Mine.sofa`), such as an HRTF measured for one person.
- **Smooth HRTF interpolation**: smoother movement of noisy sounds around the head, for more CPU.
- **Block size** (Audio page): Steam Audio processes blocks of samples. 512 at 48 kHz is about 11 ms of latency.

## The library

The build downloads the Steam Audio 4.8.1 SDK (prebuilt libraries, checked by SHA-256) and copies `phonon.dll` / `libphonon.so` next to the executables. Game builds copy it to the client. The dedicated server does not have it.

## Next steps

Occlusion and transmission through the scene's geometry (an acoustic geometry component with materials, `iplSimulatorRunDirect`), reflections and reverb (simulated on a thread of their own, with reverb computed from the listener), pathing and baked probes.
