#pragma once
// Standard MIDI files (.mid) to patterns of audio events and back: a song's tracks become patterns of notes in beats
// (with the file's tempo and meter), a pattern becomes a one-track file.
#include <filesystem>
#include <string>
#include <vector>

#include "me/audio/AudioEvent.h"

namespace me::audio {

struct MidiTrack {
    std::string name;
    int channel = 0;    // 0..15; 9 is General MIDI's drums
    int program = 0;    // the first program change (General MIDI instrument), 0 when there is none
    std::vector<PatternNote> notes;  // in beats (quarter notes) from the song's start, sorted
    bool drums() const { return channel == 9; }
};

struct MidiSong {
    float tempo = 120.0f;  // the first tempo (quarter notes per minute)
    int meterBeats = 4, meterNote = 4;
    float length = 0.0f;   // beats to the end of the last note
    std::vector<MidiTrack> tracks;  // only tracks that have notes
};

// Reads a type 0 or 1 file. False with `error` when it is not a MIDI file or is broken.
bool readMidi(const std::filesystem::path& file, MidiSong& out, std::string* error = nullptr);
bool readMidi(const std::vector<uint8_t>& bytes, MidiSong& out, std::string* error = nullptr);
// Writes a pattern as a type 0 file at `tempo` (beats = quarter notes), on `channel`.
bool writeMidi(const std::filesystem::path& file, const AudioPattern& pattern, float tempo, int meterBeats = 4, int meterNote = 4, int channel = 0,
               std::string* error = nullptr);
std::vector<uint8_t> midiBytes(const AudioPattern& pattern, float tempo, int meterBeats = 4, int meterNote = 4, int channel = 0);

}  // namespace me::audio
