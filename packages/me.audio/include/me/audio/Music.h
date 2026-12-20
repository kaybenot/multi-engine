#pragma once
// Tempo, markers, sections and transitions of an event (docs/design/audio-workstation.md, section 7): what makes an
// event music that can follow the game. An event without a tempo counts in seconds as before.
//
// Beats are the meter's beat (the denominator's note: in 6/8 an eighth); `tempo` is beats per minute of that beat.
// A marker can change the tempo and the meter from where it is; a meter change starts a new bar there.
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me::audio {

struct AudioMarker {
    std::string name;
    float time = 0.0f;       // seconds on the timeline
    float tempo = 0.0f;      // > 0: the tempo from here on
    int meterBeats = 0;      // > 0: the meter from here on (beats per bar / beat note)
    int meterNote = 0;
};

// A named range of the timeline; a looping one repeats until a transition (or a release) leaves it.
struct AudioSection {
    std::string name;
    float start = 0.0f;
    float end = 1.0f;
    bool loop = true;
};

// Where a jump lands in time: at once, on the next beat, the next bar, the end of the section the playhead is in,
// or the next marker.
enum class Quantize : uint8_t { Now, Beat, Bar, SectionEnd, Marker };
// How the music goes over: what plays stops with a short fade and the target starts (Cut), both fade across
// `fade` seconds (Crossfade), or what plays rings out by itself while the target starts (Ring).
enum class TransitionKind : uint8_t { Cut, Crossfade, Ring };

struct AudioTransition {
    std::string id;     // stable ("x1")
    std::string from;   // a section's name, "" = from anywhere
    std::string to;     // a section's or a marker's name
    Quantize quantize = Quantize::Bar;
    TransitionKind kind = TransitionKind::Crossfade;
    float fade = 0.5f;  // seconds (Crossfade; Cut fades over 10 ms)
    // When it happens by itself: while `parameter` is within [min, max] (or equals the label's index, for a labeled
    // parameter, when `label` is set). Empty parameter: only when game code asks (AudioInstance.TransitionTo).
    std::string parameter;
    float min = 0.0f, max = 1.0f;
    std::string label;

    nlohmann::json toJson() const;
    static AudioTransition fromJson(const nlohmann::json& j);
};

// A track that plays only while a condition holds (a layer of adaptive music). It is checked at bar lines (at every
// tick in an event without a tempo) and the track fades in or out over `fade`.
struct LayerCondition {
    std::string parameter;  // empty: always plays
    float min = 0.0f, max = 1.0f;
    std::string label;      // for a labeled parameter: plays while it is this label
    float fade = 0.25f;     // seconds the track takes to come in or go out
    bool active() const { return !parameter.empty(); }
};

// The tempo map of an event: its tempo and meter, changed by markers.
class TempoMap {
public:
    TempoMap() = default;
    TempoMap(float tempo, int meterBeats, int meterNote, const std::vector<AudioMarker>& markers);
    bool empty() const { return segments_.empty(); }
    // The beat (continuous) at a time, and the time of a beat.
    double beatAt(double seconds) const;
    double timeOfBeat(double beat) const;
    // The bar (0-based, continuous: 2.5 = half way through the third bar) at a time, and the time a bar starts.
    double barAt(double seconds) const;
    double timeOfBar(double bar) const;
    // The tempo and meter in force at a time.
    double tempoAt(double seconds) const;
    void meterAt(double seconds, int& beats, int& note) const;
    // The first beat / bar line at or after `seconds` (+ a tolerance of a microsecond).
    double nextBeat(double seconds) const;
    double nextBar(double seconds) const;

private:
    struct Segment {
        double time;    // seconds where it starts
        double tempo;   // beats per minute
        int beats = 4;  // per bar
        int note = 4;
        double beat0;   // beats before it
        double bar0;    // bars before it (a meter change starts a new bar)
    };
    const Segment& at(double seconds) const;
    std::vector<Segment> segments_;
};

const char* quantizeName(Quantize q);  // "now", "beat", "bar", "sectionEnd", "marker"
Quantize quantizeFrom(std::string_view name);
const char* transitionKindName(TransitionKind k);  // "cut", "crossfade", "ring"
TransitionKind transitionKindFrom(std::string_view name);

}  // namespace me::audio
