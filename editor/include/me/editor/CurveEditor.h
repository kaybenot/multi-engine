#pragma once
// Widgets for values that change: a curve of points edited in a box, curves with keys and tangents over a timeline,
// a level meter and a fader.
//
// curveEditor: points (x, y), straight lines in between, flat beyond the ends. Click empty space to add a
// point, drag a point to move it, right-click a point to delete it. The points stay sorted by x.
//
// CurveView: the curve editor of a document with a timeline (animation clips). The window keeps its data and describes
// the curves to the view every frame; the view draws them and handles the mouse: selecting keys (click, Ctrl / Shift
// adds, a box), moving them in time and value, tangent handles, zooming (wheel) and panning (middle button) the values.
//
//   view.draw("curves", axis, length, curves, selection, edit, origin, size)
//
// levelMeter / fader: what a mixer's channel strip is made of. Levels come in linear (1 = full scale) and are
// shown in decibels.
#include <functional>
#include <utility>
#include <vector>

#include <imgui.h>

#include "me/editor/Timeline.h"

namespace me::editor::ui {

struct CurveRange {
    float xMin = 0.0f, xMax = 1.0f;
    float yMin = 0.0f, yMax = 1.0f;
};

// `marker`: a vertical line at an x (the value the curve is read at now; NaN = none). `zeroLine`: a line at
// y = 0 when the range crosses it. Returns true when the points changed.
bool curveEditor(const char* id, std::vector<std::pair<float, float>>& points, const CurveRange& range, float marker, ImVec2 size, bool zeroLine = true);

// A key of a CurveView: `track` and `curve` are the window's own numbers, `key` the place in the curve.
struct CurveKeyRef {
    int track = -1, curve = -1, key = -1;
    bool operator==(const CurveKeyRef&) const = default;
};

class CurveView {
public:
    struct Key {
        float x = 0.0f, y = 0.0f;                 // seconds, value
        float inSlope = 0.0f, outSlope = 0.0f;    // value units per second
        bool handles = false;                     // the slopes can be edited: handles are drawn while it is selected
        // How far along x the handles reach (weighted tangents). < 0: not told, they are drawn at one length; 0: none on that side
        float inReach = -1.0f, outReach = -1.0f;
    };
    struct Curve {
        int track = 0, curve = 0;
        ImU32 color = 0;
        bool locked = false;  // shown and selected, not edited
        int keyCount = 0;
        std::function<Key(int key)> key;  // sorted by x
        std::function<float(float x)> evaluate;
    };
    // How the view changes the window's data.
    struct Edit {
        std::function<void(const CurveKeyRef& key, float x, float y)> move;
        std::function<void(const CurveKeyRef& key, bool in, float slope)> turn;  // the handle before (in) or after the key
        std::function<float(float x)> snap;                                      // null: keys move freely
    };
    struct Result {
        bool moved = false, turned = false;  // `edit` was called this frame (the mouse is still down)
        bool finished = false;               // the mouse was released after an edit: the undo step ends
        bool clicked = false;                // a click on empty space, at `clickedX` (not snapped)
        float clickedX = 0.0f;
    };

    // Curves that are not over a timeline from 0: where they begin, whether they are drawn beyond that and `length` (what they
    // do before and after their keys), and where keys may go.
    float start = 0.0f;
    bool endless = false;
    float low = 0.0f, high = 1e9f;
    bool normalized = false;  // every curve stretched to 0..1, to compare shapes of different sizes (call fit() after a change)
    void fit() { fit_ = true; }  // shows every value at the next draw

    // The canvas is the last item afterwards (for a context menu). `length`: what is after it is shaded, and curves are
    // flat there.
    Result draw(const char* id, const TimelineView& axis, float length, const std::vector<Curve>& curves, std::vector<CurveKeyRef>& selection, const Edit& edit,
                ImVec2 origin, ImVec2 size);
    float valueAt(float screenY) const { return fromScreenY(screenY); }  // of the last draw
    CurveKeyRef hovered() const { return hovered_; }                     // the key under the mouse (key < 0: none)

private:
    enum class Drag { None, Keys, SlopeIn, SlopeOut, Box };
    struct Range {
        int track, curve;
        float low, high;
    };
    struct Dragged {
        CurveKeyRef ref;
        float x, y;  // where the key was
    };
    void measure(const std::vector<Curve>& curves, float length);
    const Range* rangeOf(int track, int curve) const;
    float shown(const Curve& c, float y) const;  // a value as it is drawn (normalized or not)
    void drawGrid(ImDrawList* draw) const;
    void moveKeys(const std::vector<Curve>& curves, const Edit& edit, float dx, float dy) const;
    float toScreenY(float y) const;
    float fromScreenY(float y) const;

    float yMin_ = -1.0f, yMax_ = 1.0f;  // the values shown
    bool fit_ = true;
    std::vector<Range> ranges_;  // of every curve; kept while dragging, so a normalized curve does not rescale under the mouse
    ImVec2 origin_{}, size_{1, 1};
    Drag drag_ = Drag::None;
    ImVec2 dragStart_{};
    CurveKeyRef dragKey_;
    std::vector<Dragged> dragged_;
    bool edited_ = false;
    int lastFrame_ = -1;
    CurveKeyRef hovered_;
};

// A level meter, `channels` bars side by side (1 or 2): the RMS level as a solid bar, the peak as a line
// above it, a lamp at the top that stays lit after the level went over full scale (click it to clear; the
// widget keeps that by `id`). `peak` / `rms`: `channels` linear values. `gainReductionDb` < 0 draws how much a
// compressor or limiter takes off, from the top down, beside the bars.
void levelMeter(const char* id, const float* peak, const float* rms, int channels, bool clipped, ImVec2 size, float gainReductionDb = 0.0f,
                float minDb = -60.0f, float maxDb = 6.0f);

// A vertical fader in decibels with a scale beside it. Double-click: back to `resetDb`. Ctrl+click: type a
// value. At the bottom it is silence (-inf: `*db` becomes -80). Returns true when the value changed.
bool fader(const char* id, float* db, ImVec2 size, float minDb = -60.0f, float maxDb = 12.0f, float resetDb = 0.0f);

// Decibels of a linear level (-120 for silence), and the height (0..1) a level has on a meter or fader: the
// scale is denser near the top, like a console's.
float toDb(float linear);
float dbToHeight(float db, float minDb, float maxDb);
float heightToDb(float height, float minDb, float maxDb);

}  // namespace me::editor::ui
