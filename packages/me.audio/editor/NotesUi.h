#pragma once
// The notes of a pattern (AudioPattern: instrument tracks of audio events) in the Audio Designer's Notes tab: a piano
// roll (keys up the side, beats across; click to add a note, drag to move it, drag its right end to change its length,
// right-click or Delete to remove it, velocities in a lane below) and a step sequencer (a row per key, a cell per step:
// click to switch a step on or off), the way drum patterns are usually written.
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "me/audio/AudioEvent.h"

namespace me::editor::audioui {

// What the piano roll keeps between frames (its zoom, where it is scrolled to, the selection).
struct NotesView {
    float pxPerBeat = 64.0f;
    float rowHeight = 14.0f;
    float scrollKey = 72.0f;   // the key at the top of the view
    double grid = 0.25;        // beats a note snaps to (0.25 = a sixteenth in 4/4)
    float noteLength = 0.25f;  // beats of a new note (the last one drawn or resized)
    int velocity = 100;        // of a new note
    bool steps = false;        // the step sequencer instead of the piano roll
    std::set<int> selected;    // notes by index
    // dragging
    int drag = -1, dragKind = 0;  // note; 1 move, 2 length, 3 velocity
    float grabBeat = 0.0f;
    int grabKey = 0;
    std::vector<audio::PatternNote> originNotes;
    float origin = 0.0f;  // pixels the beats are scrolled by
    int lastHeard = -1;
    bool fitted = false;
};

struct NotesContext {
    float playhead = -1.0f;  // beats into the pattern while the preview plays (< 0: not playing)
    int beatsPerBar = 4;
    // names of keys the instrument maps (a drum kit's zones: 36 = "Kick"); empty: note names (C4)
    std::function<std::string(int key)> keyName;
    std::vector<int> stepKeys;  // the step sequencer's rows (a drum kit's keys); empty: the pattern's keys and some around
    // hear a note when it is drawn (the editor plays the instrument for a moment), or null
    std::function<void(int key, int velocity)> audition;
};

// "C4", "F#2" (MIDI key; 60 = C4).
std::string noteName(int key);
// The piano roll or the step sequencer (view.steps) of `pattern`, filling the space left. True when it changed.
bool notesEditor(audio::AudioPattern& pattern, NotesView& view, const NotesContext& ctx);

}  // namespace me::editor::audioui
