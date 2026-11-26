#pragma once
// Widgets for values that change: a curve of points edited in a box, a level meter and a fader.
//
// curveEditor: points (x, y), straight lines in between, flat beyond the ends. Click empty space to add a
// point, drag a point to move it, right-click a point to delete it. The points stay sorted by x.
//
// levelMeter / fader: what a mixer's channel strip is made of. Levels come in linear (1 = full scale) and are
// shown in decibels.
#include <utility>
#include <vector>

#include <imgui.h>

namespace me::editor::ui {

struct CurveRange {
    float xMin = 0.0f, xMax = 1.0f;
    float yMin = 0.0f, yMax = 1.0f;
};

// `marker`: a vertical line at an x (the value the curve is read at now; NaN = none). `zeroLine`: a line at
// y = 0 when the range crosses it. Returns true when the points changed.
bool curveEditor(const char* id, std::vector<std::pair<float, float>>& points, const CurveRange& range, float marker, ImVec2 size, bool zeroLine = true);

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
