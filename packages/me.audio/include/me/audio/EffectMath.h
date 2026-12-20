#pragma once
// The responses of built-in effects, for editors that draw them (the EQ's curve, the filter's response, the
// compressor's transfer curve): the same math the effects run with.
namespace me::audio {

// The magnitude (linear) at `at` Hz of a band of the EQ ("me.eq"): type 0 bell, 1 low shelf, 2 high shelf, 3 / 4 low
// cut 12 / 24 dB, 5 / 6 high cut 12 / 24 dB, 7 notch.
float eqBandMagnitude(int type, float rate, float frequency, float gainDb, float q, float at);
// The magnitude at `at` Hz of the filter ("me.filter"): mode 0 low-pass, 1 high-pass, 2 band-pass, 3 notch; slope 0 / 1
// = 12 / 24 dB per octave; resonance 0..1.
float filterMagnitude(int mode, int slope, float cutoff, float resonance, float rate, float at);
// The level out (dB) of the compressor ("me.compressor") for a steady level in (dB), make-up left out.
float compressorCurve(float inDb, float thresholdDb, float ratio, float kneeDb);

}  // namespace me::audio
