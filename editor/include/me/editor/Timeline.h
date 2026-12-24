#pragma once
// The time axis editors of timed things share (audio events, animation clips, actions, the profiler): how
// seconds map to pixels, zooming and panning with the mouse, the ruler, the playhead, snapping, and the pieces
// every timeline needs (a selection rectangle, a horizontal scrollbar).
//
// A window owns a TimelineView (its zoom and where it is scrolled to) and lays out its own rows; the view
// answers "where is time t" and handles the input that is the same everywhere:
//
//   view.begin(lanesMin, lanesMax, length);          // Ctrl+wheel zooms at the cursor, the middle button pans,
//                                                    // the wheel scrolls; "fit" shows everything
//   view.drawRuler(dl, rulerMin, rulerMax);
//   if (view.rulerInput("ruler", rulerMin, rulerMax, &t)) playhead = t;   // click or drag in the ruler
//   const float x = view.x(clip.start);
//   view.drawPlayhead(dl, playhead, top, bottom);
//   view.scrollbar("scroll", width, length);
//
// The same keys and mouse in every editor is the point: do not handle zoom or pan next to it.
#include <functional>
#include <string>
#include <vector>

#include <imgui.h>

namespace me::editor {

// A tempo map for a timeline that counts in bars and beats (music): the beat and bar (both continuous, 0-based) at
// a time and back. Beats are the meter's beat.
struct MusicalGrid {
    std::function<double(double seconds)> beatAt;
    std::function<double(double beat)> timeOfBeat;
    std::function<double(double seconds)> barAt;
    std::function<double(double bar)> timeOfBar;
    explicit operator bool() const { return beatAt && timeOfBeat && barAt && timeOfBar; }
};

class TimelineView {
public:
    float pxPerSecond = 120.0f;
    double origin = 0.0;  // the time at the left edge of the lanes
    bool snapping = true;
    double snapStep = 0.05;  // seconds of the grid things snap to
    // > 0: the ruler and the grid count frames at this rate (animation clips) instead of seconds.
    double frameRate = 0.0;
    // Set: the ruler counts bars (1, 2, 3 ...) and beats, the grid follows them, and things snap to `snapBeats`
    // (1 = a beat, 0.5 = half a beat, 1/3 = a triplet, 0 = a bar) instead of `snapStep`.
    MusicalGrid music;
    double snapBeats = 1.0;

    // Once per frame, with the rectangle of the lanes (where time is drawn) and the length of what is shown:
    // handles zoom (Ctrl + wheel, at the cursor), pan (middle button drag; Shift + wheel or a horizontal wheel)
    // while the mouse is over it, and keeps the view inside [0, length + a margin].
    void begin(ImVec2 min, ImVec2 max, double length);
    // Shows [from, to] in the lanes' width.
    void fit(double from, double to);
    // An axis without the view's own input: exactly [from, to] between the two edges.
    void place(ImVec2 min, ImVec2 max, double from, double to);
    // The time under an x of the screen, and back.
    double time(float screenX) const { return origin + static_cast<double>(screenX - min_.x) / pxPerSecond; }
    float x(double t) const { return min_.x + static_cast<float>((t - origin) * pxPerSecond); }
    float width() const { return max_.x - min_.x; }
    double visibleSeconds() const { return static_cast<double>(width()) / pxPerSecond; }
    bool hovered() const { return hovered_; }

    // `t` moved to the grid, or to one of `edges` (other clips' starts and ends, the playhead) when it is
    // within a few pixels of it. Shift held: as it is.
    double snap(double t, const std::vector<double>* edges = nullptr) const;

    // Ticks and labels ("1 s", "1.5", "250 ms") that fit the zoom.
    void drawRuler(ImDrawList* draw, ImVec2 min, ImVec2 max) const;
    // Grid lines under the lanes at the ruler's ticks.
    void drawGrid(ImDrawList* draw, float top, float bottom) const;
    // An invisible item over the ruler: true while it is clicked or dragged, with the time under the mouse
    // (not snapped: the caller decides). Place it before other items at the same spot.
    bool rulerInput(const char* id, ImVec2 min, ImVec2 max, double* t);
    void drawPlayhead(ImDrawList* draw, double t, float top, float bottom, bool head = true) const;
    // A scrollbar for the view's place in [0, length]; false when everything is visible (nothing is drawn).
    bool scrollbar(const char* id, float width, double length);

private:
    ImVec2 min_{0, 0}, max_{1, 1};
    double length_ = 1.0;
    bool hovered_ = false;
    void clamp();
    double tickStep(double* labelStep) const;
};

// A rectangle dragged out on empty space, to select what it touches. begin() on the click, then every frame
// update(): true while it is dragged, with the rectangle (min <= max). Draws itself.
class BoxSelect {
public:
    void begin(ImVec2 at) {
        active_ = true;
        from_ = at;
    }
    bool active() const { return active_; }
    bool update(ImDrawList* draw, ImVec2* min, ImVec2* max);

private:
    bool active_ = false;
    ImVec2 from_{0, 0};
};

}  // namespace me::editor
