#include "me/editor/Timeline.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"

namespace me::editor {

namespace {
constexpr float kMinZoom = 4.0f, kMaxZoom = 20000.0f;  // pixels per second
constexpr float kSnapPixels = 7.0f;
}  // namespace

void TimelineView::clamp() {
    pxPerSecond = std::clamp(pxPerSecond, kMinZoom, kMaxZoom);
    const double visible = visibleSeconds();
    const double last = std::max(0.0, length_ + visible * 0.25 - visible);  // a quarter of a screen past the end
    origin = std::clamp(origin, 0.0, last);
}

void TimelineView::begin(ImVec2 min, ImVec2 max, double length) {
    min_ = min;
    max_ = ImVec2(std::max(max.x, min.x + 1.0f), max.y);
    length_ = std::max(length, 0.001);
    const ImGuiIO& io = ImGui::GetIO();
    hovered_ = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && io.MousePos.x >= min_.x &&
               io.MousePos.x <= max_.x && io.MousePos.y >= min_.y && io.MousePos.y <= max_.y;
    if (hovered_) {
        if (io.KeyCtrl && io.MouseWheel != 0.0f) {  // zoom, keeping the time under the cursor where it is
            const double at = time(io.MousePos.x);
            pxPerSecond = std::clamp(pxPerSecond * std::pow(1.2f, io.MouseWheel), kMinZoom, kMaxZoom);
            origin = at - static_cast<double>(io.MousePos.x - min_.x) / pxPerSecond;
        } else if (io.KeyShift && io.MouseWheel != 0.0f) {
            origin -= static_cast<double>(io.MouseWheel) * 60.0 / pxPerSecond;
        }
        if (io.MouseWheelH != 0.0f) origin -= static_cast<double>(io.MouseWheelH) * 60.0 / pxPerSecond;
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) origin -= static_cast<double>(io.MouseDelta.x) / pxPerSecond;
    }
    clamp();
}

void TimelineView::fit(double from, double to) {
    const double span = std::max(0.01, to - from);
    pxPerSecond = std::clamp(static_cast<float>(static_cast<double>(std::max(40.0f, width() - 24.0f)) / span), kMinZoom, kMaxZoom);
    origin = std::max(0.0, from - 12.0 / pxPerSecond);
}

void TimelineView::place(ImVec2 min, ImVec2 max, double from, double to) {
    min_ = min;
    max_ = ImVec2(std::max(max.x, min.x + 1.0f), max.y);
    origin = from;
    pxPerSecond = static_cast<float>(static_cast<double>(width()) / std::max(to - from, 1e-6));
    hovered_ = false;
}

double TimelineView::snap(double t, const std::vector<double>* edges) const {
    if (!snapping || ImGui::GetIO().KeyShift) return t;
    double best = snapStep > 0.0 ? std::round(t / snapStep) * snapStep : t;
    if (music) {
        if (snapBeats <= 0.0) best = music.timeOfBar(std::max(0.0, std::round(music.barAt(t))));
        else best = music.timeOfBeat(std::max(0.0, std::round(music.beatAt(t) / snapBeats) * snapBeats));
    }
    if (edges) {
        double bestDistance = static_cast<double>(kSnapPixels) / pxPerSecond;
        for (double e : *edges) {
            const double d = std::fabs(e - t);
            if (d < bestDistance) {
                bestDistance = d;
                best = e;
            }
        }
    }
    return best;
}

// The distance between minor ticks so that they are at least a few pixels apart; labels on every `labelStep`.
double TimelineView::tickStep(double* labelStep) const {
    static const double kSeconds[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.25, 0.5, 1, 2, 5, 10, 30, 60, 120, 300, 600, 1800, 3600};
    static const double kFrames[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800, 3600, 18000, 108000};
    const bool frames = frameRate > 0.0;
    const double* steps = frames ? kFrames : kSeconds;
    const size_t count = frames ? sizeof(kFrames) / sizeof(kFrames[0]) : sizeof(kSeconds) / sizeof(kSeconds[0]);
    const double unit = frames ? 1.0 / frameRate : 1.0;  // seconds of one step unit
    double minor = steps[count - 1] * unit, label = minor;
    for (size_t i = 0; i < count; ++i)
        if (steps[i] * unit * pxPerSecond >= 7.0) {
            minor = steps[i] * unit;
            break;
        }
    for (size_t i = 0; i < count; ++i)
        if (steps[i] * unit * pxPerSecond >= (frames ? 50.0 : 70.0) && steps[i] * unit >= minor) {
            label = steps[i] * unit;
            break;
        }
    if (labelStep) *labelStep = std::max(label, minor);
    return minor;
}

void TimelineView::drawRuler(ImDrawList* draw, ImVec2 min, ImVec2 max) const {
    draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
    if (music) {  // bars (labelled 1, 2, 3 ...) and their beats
        const ImU32 tick = ui::color(ui::Role::TextDim);
        draw->PushClipRect(min, max, true);
        const double t0 = std::max(0.0, origin), t1 = origin + visibleSeconds();
        const double barWidth = (music.timeOfBar(music.barAt(t0) + 1.0) - music.timeOfBar(music.barAt(t0))) * pxPerSecond;
        const int every = barWidth >= 28.0 ? 1 : barWidth >= 14.0 ? 2 : barWidth >= 6.0 ? 4 : 16;  // labels that fit
        for (double bar = std::floor(music.barAt(t0)); ; bar += 1.0) {
            const double tb = music.timeOfBar(bar);
            if (tb > t1) break;
            const float sx = x(tb);
            const bool labelled = static_cast<long long>(bar) % every == 0;
            draw->AddLine(ImVec2(sx, max.y - (labelled ? 12.0f : 7.0f)), ImVec2(sx, max.y), tick);
            if (labelled) {
                char text[16];
                std::snprintf(text, sizeof(text), "%lld", static_cast<long long>(bar) + 1);
                draw->AddText(ImVec2(sx + 3.0f, min.y + 2.0f), tick, text);
            }
            // its beats, when there is room
            const double tn = music.timeOfBar(bar + 1.0);
            for (double beat = std::floor(music.beatAt(tb)) + 1.0;; beat += 1.0) {
                const double bt = music.timeOfBeat(beat);
                if (bt >= tn - 1e-9 || bt > t1) break;
                if ((tn - tb) * pxPerSecond < 40.0) break;
                const float bx = x(bt);
                draw->AddLine(ImVec2(bx, max.y - 4.0f), ImVec2(bx, max.y), tick);
            }
        }
        draw->PopClipRect();
        return;
    }
    double labelStep = 1.0;
    const double minor = tickStep(&labelStep);
    const ImU32 tick = ui::color(ui::Role::TextDim);
    draw->PushClipRect(min, max, true);
    const double first = std::floor(origin / minor) * minor;
    for (double t = first; t <= origin + visibleSeconds() + minor; t += minor) {
        if (t < -1e-9) continue;
        const float sx = x(t);
        const double inLabel = std::fabs(std::remainder(t, labelStep));
        const bool major = inLabel < minor * 0.01;
        draw->AddLine(ImVec2(sx, max.y - (major ? 10.0f : 5.0f)), ImVec2(sx, max.y), tick);
        if (!major) continue;
        char text[32];
        if (frameRate > 0.0) std::snprintf(text, sizeof(text), "%lld", std::llround(t * frameRate));
        else if (labelStep >= 60.0) std::snprintf(text, sizeof(text), "%d:%02d", static_cast<int>(t) / 60, static_cast<int>(t) % 60);
        else if (labelStep >= 1.0) std::snprintf(text, sizeof(text), "%.0f s", t);
        else if (labelStep >= 0.01) std::snprintf(text, sizeof(text), "%.2f", t);
        else std::snprintf(text, sizeof(text), "%.0f ms", t * 1000.0);
        draw->AddText(ImVec2(sx + 3.0f, min.y + 2.0f), tick, text);
    }
    draw->PopClipRect();
}

void TimelineView::drawGrid(ImDrawList* draw, float top, float bottom) const {
    if (music) {  // bar lines strong, beats faint (when they are far enough apart)
        const ImU32 line = ui::color(ui::Role::Grid), strong = ui::color(ui::Role::GridMajor);
        const double t0 = std::max(0.0, origin), t1 = origin + visibleSeconds();
        for (double bar = std::floor(music.barAt(t0));; bar += 1.0) {
            const double tb = music.timeOfBar(bar);
            if (tb > t1) break;
            const float sx = x(tb);
            if (sx >= min_.x && sx <= max_.x) draw->AddLine(ImVec2(sx, top), ImVec2(sx, bottom), strong);
            const double tn = music.timeOfBar(bar + 1.0);
            if ((tn - tb) * pxPerSecond < 60.0) continue;
            for (double beat = std::floor(music.beatAt(tb)) + 1.0;; beat += 1.0) {
                const double bt = music.timeOfBeat(beat);
                if (bt >= tn - 1e-9 || bt > t1) break;
                const float bx = x(bt);
                if (bx >= min_.x && bx <= max_.x) draw->AddLine(ImVec2(bx, top), ImVec2(bx, bottom), line);
            }
        }
        return;
    }
    double labelStep = 1.0;
    const double minor = tickStep(&labelStep);
    const ImU32 line = ui::color(ui::Role::Grid), strong = ui::color(ui::Role::GridMajor);
    const double first = std::floor(origin / labelStep) * labelStep;
    (void)minor;
    for (double t = first; t <= origin + visibleSeconds() + labelStep; t += labelStep) {
        if (t < -1e-9) continue;
        const float sx = x(t);
        if (sx < min_.x || sx > max_.x) continue;
        const bool whole = std::fabs(std::remainder(t, std::max(1.0, labelStep * 5.0))) < labelStep * 0.01;
        draw->AddLine(ImVec2(sx, top), ImVec2(sx, bottom), whole ? strong : line);
    }
}

bool TimelineView::rulerInput(const char* id, ImVec2 min, ImVec2 max, double* t) {
    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, max.x - min.x), std::max(1.0f, max.y - min.y)));
    if (!ImGui::IsItemActive()) return false;
    if (t) *t = std::max(0.0, time(ImGui::GetIO().MousePos.x));
    return true;
}

void TimelineView::drawPlayhead(ImDrawList* draw, double t, float top, float bottom, bool head) const {
    const float sx = x(t);
    if (sx < min_.x - 6.0f || sx > max_.x + 6.0f) return;
    const ImU32 c = ui::color(ui::Role::Playhead);
    draw->AddLine(ImVec2(sx, top), ImVec2(sx, bottom), c, 1.5f);
    if (head) draw->AddTriangleFilled(ImVec2(sx - 5.0f, top), ImVec2(sx + 5.0f, top), ImVec2(sx, top + 8.0f), c);
}

bool TimelineView::scrollbar(const char* id, float width, double length) {
    const double visible = static_cast<double>(width) / pxPerSecond;
    const double total = std::max(length + visible * 0.25, origin + visible);
    if (visible >= total - 1e-6) return false;
    const float height = ImGui::GetStyle().ScrollbarSize * 0.8f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, height));
    const bool active = ImGui::IsItemActive();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float round = ui::rounding(ui::Shape::Scrollbar);
    draw->AddRectFilled(p0, ImVec2(p0.x + width, p0.y + height), ImGui::GetColorU32(ImGuiCol_ScrollbarBg), round);
    const float grabWidth = std::max(24.0f, static_cast<float>(visible / total) * width);
    const float travel = width - grabWidth;
    if (active && travel > 0.0f) {
        origin += static_cast<double>(ImGui::GetIO().MouseDelta.x) / travel * (total - visible);
        origin = std::clamp(origin, 0.0, total - visible);
    }
    const float grabX = p0.x + (total > visible ? static_cast<float>(origin / (total - visible)) * travel : 0.0f);
    draw->AddRectFilled(ImVec2(grabX, p0.y + 1.0f), ImVec2(grabX + grabWidth, p0.y + height - 1.0f),
                        ImGui::GetColorU32(active ? ImGuiCol_ScrollbarGrabActive : ImGui::IsItemHovered() ? ImGuiCol_ScrollbarGrabHovered : ImGuiCol_ScrollbarGrab), round);
    return true;
}

bool BoxSelect::update(ImDrawList* draw, ImVec2* min, ImVec2* max) {
    if (!active_) return false;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        active_ = false;
        return false;
    }
    const ImVec2 to = ImGui::GetIO().MousePos;
    const ImVec2 a(std::min(from_.x, to.x), std::min(from_.y, to.y)), b(std::max(from_.x, to.x), std::max(from_.y, to.y));
    if (b.x - a.x < 3.0f && b.y - a.y < 3.0f) return false;  // a click, not a drag yet
    draw->AddRectFilled(a, b, ui::color(ui::Role::Accent, 0.15f));
    draw->AddRect(a, b, ui::color(ui::Role::Accent, 0.9f));
    if (min) *min = a;
    if (max) *max = b;
    return true;
}

}  // namespace me::editor
