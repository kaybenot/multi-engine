#include "me/editor/CurveEditor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"

namespace me::editor::ui {

bool curveEditor(const char* id, std::vector<std::pair<float, float>>& points, const CurveRange& range, float marker, ImVec2 size, bool zeroLine) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    if (size.x <= 0) size.x = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("##canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(ImGuiCol_FrameBg), rounding(Shape::Frame));
    const float xMin = range.xMin, xMax = range.xMax > range.xMin ? range.xMax : range.xMin + 1.0f;
    const float yMin = range.yMin, yMax = range.yMax > range.yMin ? range.yMax : range.yMin + 1.0f;
    auto toScreen = [&](float x, float y) {
        return ImVec2(p0.x + (x - xMin) / (xMax - xMin) * size.x, p1.y - (std::clamp(y, yMin, yMax) - yMin) / (yMax - yMin) * size.y);
    };
    auto fromScreen = [&](ImVec2 s, float& x, float& y) {
        x = std::clamp(xMin + (s.x - p0.x) / size.x * (xMax - xMin), xMin, xMax);
        y = std::clamp(yMin + (p1.y - s.y) / size.y * (yMax - yMin), yMin, yMax);
    };
    if (zeroLine && yMin < 0 && yMax > 0) dl->AddLine(toScreen(xMin, 0), toScreen(xMax, 0), ImGui::GetColorU32(ImGuiCol_Border));
    // the curve
    const ImU32 lineColor = color(Role::Accent);
    dl->PushClipRect(p0, p1, true);
    if (points.empty()) {
        dl->AddLine(toScreen(xMin, 0), toScreen(xMax, 0), lineColor, 2.0f);
    } else {
        ImVec2 prev = toScreen(xMin, points.front().second);
        for (const auto& [x, y] : points) {
            const ImVec2 s = toScreen(x, y);
            dl->AddLine(prev, s, lineColor, 2.0f);
            prev = s;
        }
        dl->AddLine(prev, toScreen(xMax, points.back().second), lineColor, 2.0f);
    }
    if (!std::isnan(marker)) {
        const float mx = toScreen(std::clamp(marker, xMin, xMax), yMin).x;
        dl->AddLine(ImVec2(mx, p0.y), ImVec2(mx, p1.y), color(Role::Warn, 0.8f), 1.5f);
    }
    dl->PopClipRect();
    // points: drag, right-click to delete, click empty space to add
    bool changed = false;
    static int dragging = -1;
    static ImGuiID dragOwner = 0;
    const ImGuiID self = ImGui::GetItemID();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    int hoveredPoint = -1;
    for (size_t i = 0; i < points.size(); ++i) {
        const ImVec2 s = toScreen(points[i].first, points[i].second);
        const bool near = std::fabs(mouse.x - s.x) < 6 && std::fabs(mouse.y - s.y) < 6;
        if (near && hovered) hoveredPoint = static_cast<int>(i);
        const bool hot = near || (dragOwner == self && dragging == static_cast<int>(i));
        dl->AddCircleFilled(s, hot ? 5.5f : 4.0f, hot ? color(Role::Handle) : lineColor);
    }
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hoveredPoint >= 0) {
            dragging = hoveredPoint;
        } else {
            float x, y;
            fromScreen(mouse, x, y);
            points.emplace_back(x, y);
            std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (size_t i = 0; i < points.size(); ++i)
                if (points[i].first == x && points[i].second == y) dragging = static_cast<int>(i);
            changed = true;
        }
        dragOwner = self;
    }
    if (dragOwner == self && dragging >= 0 && dragging < static_cast<int>(points.size())) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            float x, y;
            fromScreen(mouse, x, y);
            if (x != points[static_cast<size_t>(dragging)].first || y != points[static_cast<size_t>(dragging)].second) {
                points[static_cast<size_t>(dragging)] = {x, y};
                // keep the order without losing the dragged point
                while (dragging > 0 && points[static_cast<size_t>(dragging - 1)].first > x) {
                    std::swap(points[static_cast<size_t>(dragging)], points[static_cast<size_t>(dragging - 1)]);
                    --dragging;
                }
                while (dragging + 1 < static_cast<int>(points.size()) && points[static_cast<size_t>(dragging + 1)].first < x) {
                    std::swap(points[static_cast<size_t>(dragging)], points[static_cast<size_t>(dragging + 1)]);
                    ++dragging;
                }
                changed = true;
            }
            ImGui::SetTooltip("%.2f -> %.1f", points[static_cast<size_t>(dragging)].first, points[static_cast<size_t>(dragging)].second);
        } else {
            dragging = -1;
            dragOwner = 0;
        }
    }
    if (hovered && hoveredPoint >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        points.erase(points.begin() + hoveredPoint);
        if (dragOwner == self) dragging = -1;
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

// ============================================================================ curves over a timeline

namespace {

constexpr float kCurvePad = 8.0f;     // pixels free above and below the values
constexpr float kKeyReach = 6.0f;     // how near the mouse has to be to a key or a handle
constexpr float kHandleLength = 50.0f;
constexpr float kKeyGap = 1e-3f;      // keys of a curve stay this far apart in time

const CurveView::Curve* findCurve(const std::vector<CurveView::Curve>& curves, const CurveKeyRef& ref) {
    for (const CurveView::Curve& c : curves)
        if (c.track == ref.track && c.curve == ref.curve) return ref.key >= 0 && ref.key < c.keyCount ? &c : nullptr;
    return nullptr;
}

bool contains(const std::vector<CurveKeyRef>& refs, const CurveKeyRef& ref) { return std::find(refs.begin(), refs.end(), ref) != refs.end(); }

}  // namespace

float CurveView::toScreenY(float y) const { return origin_.y + size_.y - kCurvePad - (y - yMin_) / (yMax_ - yMin_) * (size_.y - 2.0f * kCurvePad); }

float CurveView::fromScreenY(float y) const { return yMin_ + (origin_.y + size_.y - kCurvePad - y) / (size_.y - 2.0f * kCurvePad) * (yMax_ - yMin_); }

void CurveView::measure(const std::vector<Curve>& curves, float length) {
    ranges_.clear();
    for (const Curve& c : curves) {
        float low = 1e30f, high = -1e30f;
        for (int i = 0; i <= 64; ++i) {
            const float v = c.evaluate(start + (length - start) * static_cast<float>(i) / 64.0f);
            low = std::min(low, v), high = std::max(high, v);
        }
        for (int k = 0; k < c.keyCount; ++k) {
            const float v = c.key(k).y;
            low = std::min(low, v), high = std::max(high, v);
        }
        ranges_.push_back({c.track, c.curve, low, high});
    }
}

const CurveView::Range* CurveView::rangeOf(int track, int curve) const {
    for (const Range& r : ranges_)
        if (r.track == track && r.curve == curve) return &r;
    return nullptr;
}

float CurveView::shown(const Curve& c, float y) const {
    if (!normalized) return y;
    const Range* r = rangeOf(c.track, c.curve);
    return r && r->high - r->low > 1e-6f ? (y - r->low) / (r->high - r->low) : 0.5f;  // a flat curve: in the middle
}

void CurveView::drawGrid(ImDrawList* draw) const {
    const float raw = (yMax_ - yMin_) / 6.0f;
    const float magnitude = std::pow(10.0f, std::floor(std::log10(std::max(raw, 1e-6f))));
    const float step = raw / magnitude < 2 ? 2 * magnitude : raw / magnitude < 5 ? 5 * magnitude : 10 * magnitude;
    const float first = std::ceil(yMin_ / step) * step;
    for (int i = 0; i < 64; ++i) {  // counted: a step too small for the value would never end
        const float v = first + static_cast<float>(i) * step;
        if (v > yMax_) break;
        const bool zero = std::fabs(v) < step * 0.01f;
        const float y = toScreenY(v);
        draw->AddLine(ImVec2(origin_.x, y), ImVec2(origin_.x + size_.x, y), color(zero ? Role::GridMajor : Role::Grid));
        char label[24];
        std::snprintf(label, sizeof(label), "%g", zero ? 0.0f : v);
        draw->AddText(ImVec2(origin_.x + 3, y - ImGui::GetFontSize()), color(Role::TextDim), label);
    }
}

// The dragged keys go by dx, dy from where they were. They stay between the keys that are not dragged.
void CurveView::moveKeys(const std::vector<Curve>& curves, const Edit& edit, float dx, float dy) const {
    // dragged_ is in the order of the curves and their keys
    CurveKeyRef previous;
    float previousX = 0.0f;
    for (size_t i = 0; i < dragged_.size(); ++i) {
        const Dragged& d = dragged_[i];
        const Curve* c = findCurve(curves, d.ref);
        if (!c || c->locked) continue;
        const bool afterDragged = previous.track == d.ref.track && previous.curve == d.ref.curve && previous.key + 1 == d.ref.key;
        float low = this->low, high = this->high;
        if (afterDragged) low = previousX + kKeyGap;
        else if (d.ref.key > 0) low = c->key(d.ref.key - 1).x + kKeyGap;
        // the next key that stays, with room for the dragged ones before it
        int next = d.ref.key + 1;
        for (size_t j = i + 1; j < dragged_.size() && dragged_[j].ref == CurveKeyRef{d.ref.track, d.ref.curve, next}; ++j) ++next;
        if (next == c->keyCount) high -= kKeyGap * static_cast<float>(next - d.ref.key - 1);
        else high = c->key(next).x - kKeyGap * static_cast<float>(next - d.ref.key);
        const float x = std::clamp(edit.snap ? edit.snap(d.x + dx) : d.x + dx, low, std::max(low, high));
        float scale = 1.0f;
        if (const Range* r = normalized ? rangeOf(d.ref.track, d.ref.curve) : nullptr; r && r->high - r->low > 1e-6f) scale = r->high - r->low;
        edit.move(d.ref, x, d.y + dy * scale);
        previous = d.ref;
        previousX = x;
    }
}

CurveView::Result CurveView::draw(const char* id, const TimelineView& axis, float length, const std::vector<Curve>& curves, std::vector<CurveKeyRef>& selection,
                                  const Edit& edit, ImVec2 origin, ImVec2 size) {
    Result result;
    origin_ = origin;
    size_ = ImVec2(std::max(size.x, 1.0f), std::max(size.y, 2.0f * kCurvePad + 1.0f));
    const ImVec2 end(origin_.x + size_.x, origin_.y + size_.y);
    if (lastFrame_ != ImGui::GetFrameCount() - 1) drag_ = Drag::None;  // it was hidden: a drag begun then is over
    lastFrame_ = ImGui::GetFrameCount();
    if (drag_ == Drag::None && (fit_ || normalized)) measure(curves, length);
    if (fit_ && !curves.empty()) {
        float low = 1e30f, high = -1e30f;
        for (const Range& r : ranges_) low = std::min(low, r.low), high = std::max(high, r.high);
        if (normalized) low = 0.0f, high = 1.0f;
        const float pad = std::max((high - low) * 0.1f, 0.05f);
        yMin_ = low - pad;
        yMax_ = high + pad;
        fit_ = false;
    }

    ImGui::SetCursorScreenPos(origin_);
    ImGui::InvisibleButton(id, size_);
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    if (ImGui::IsItemHovered()) {
        if (io.MouseWheel != 0.0f && !io.KeyCtrl && !io.KeyShift) {  // zooms the values around the mouse (Ctrl and Shift: the time axis)
            const float at = fromScreenY(mouse.y);
            const float k = io.MouseWheel > 0 ? 1.0f / 1.15f : 1.15f;
            if ((yMax_ - yMin_) * k > 1e-5f && (yMax_ - yMin_) * k < 1e9f) {
                yMin_ = at - (at - yMin_) * k;
                yMax_ = at + (yMax_ - at) * k;
            }
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) {
            const float dy = io.MouseDelta.y / (size_.y - 2.0f * kCurvePad) * (yMax_ - yMin_);
            yMin_ += dy, yMax_ += dy;
        }
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin_, end, color(Role::Canvas));
    draw->PushClipRect(origin_, end, true);
    drawGrid(draw);
    draw->AddRectFilled(ImVec2(std::max(axis.x(length), origin_.x), origin_.y), end, color(Role::Shade));
    if (endless) draw->AddRectFilled(origin_, ImVec2(std::min(axis.x(start), end.x), end.y), color(Role::Shade));
    CurveKeyRef hit;
    int hitSide = 0;  // -1: the handle before the key, 1: the one after it
    const auto touched = [&](ImVec2 p) { return std::fabs(mouse.x - p.x) < kKeyReach && std::fabs(mouse.y - p.y) < kKeyReach; };
    std::vector<ImVec2> line;
    for (const Curve& c : curves) {
        line.clear();
        for (float x = origin_.x; x <= end.x; x += 2.0f)
            line.emplace_back(x, toScreenY(shown(c, c.evaluate(endless ? static_cast<float>(axis.time(x)) : std::clamp(static_cast<float>(axis.time(x)), 0.0f, length)))));
        draw->AddPolyline(line.data(), static_cast<int>(line.size()), c.color, 1.5f);
        for (int k = 0; k < c.keyCount; ++k) {
            const Key key = c.key(k);
            const CurveKeyRef ref{c.track, c.curve, k};
            const ImVec2 at(axis.x(key.x), toScreenY(shown(c, key.y)));
            const bool selected = contains(selection, ref);
            draw->AddCircleFilled(at, selected ? 5.0f : 4.0f, selected ? color(Role::Highlight) : c.color);
            if (touched(at)) hit = ref, hitSide = 0;
            if (!selected || !key.handles || c.locked || normalized) continue;
            for (int side : {-1, 1}) {
                const float dx = axis.pxPerSecond;
                const float dy = -(side < 0 ? key.inSlope : key.outSlope) * (size_.y - 2.0f * kCurvePad) / (yMax_ - yMin_);
                const float told = side < 0 ? key.inReach : key.outReach;
                if (told == 0.0f) continue;
                const float reach = static_cast<float>(side) * (told > 0.0f ? told : kHandleLength / std::sqrt(dx * dx + dy * dy));
                const ImVec2 handle(at.x + dx * reach, at.y + dy * reach);
                draw->AddLine(at, handle, color(Role::Handle, 0.6f));
                draw->AddCircle(handle, 4.0f, color(Role::Handle));
                if (touched(handle)) hit = ref, hitSide = side;
            }
        }
    }
    draw->PopClipRect();
    hovered_ = hitSide == 0 ? hit : CurveKeyRef{};

    if (ImGui::IsItemActivated()) {
        dragStart_ = mouse;
        edited_ = false;
        const bool add = io.KeyCtrl || io.KeyShift;
        if (hit.key >= 0) {
            if (hitSide == 0 && !contains(selection, hit)) {
                if (!add) selection.clear();
                selection.push_back(hit);
            }
            drag_ = hitSide < 0 ? Drag::SlopeIn : hitSide > 0 ? Drag::SlopeOut : Drag::Keys;
            dragKey_ = hit;
            dragged_.clear();
            for (const Curve& c : curves)
                for (int k = 0; k < c.keyCount; ++k)
                    if (const CurveKeyRef ref{c.track, c.curve, k}; contains(selection, ref)) dragged_.push_back({ref, c.key(k).x, c.key(k).y});
        } else {
            drag_ = Drag::Box;
            if (!add) selection.clear();
        }
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2)) {
        if (drag_ == Drag::Keys) {
            moveKeys(curves, edit, (mouse.x - dragStart_.x) / axis.pxPerSecond, fromScreenY(mouse.y) - fromScreenY(dragStart_.y));
            result.moved = edited_ = true;
        } else if (drag_ == Drag::SlopeIn || drag_ == Drag::SlopeOut) {
            if (const Curve* c = findCurve(curves, dragKey_)) {
                const Key key = c->key(dragKey_.key);
                const float side = drag_ == Drag::SlopeIn ? -1.0f : 1.0f;
                const float dx = std::max((mouse.x - axis.x(key.x)) * side, 1.0f) / axis.pxPerSecond;
                edit.turn(dragKey_, drag_ == Drag::SlopeIn, (fromScreenY(mouse.y) - key.y) * side / dx);
                result.turned = edited_ = true;
            }
        } else if (drag_ == Drag::Box) {
            draw->AddRect(ImVec2(std::min(dragStart_.x, mouse.x), std::min(dragStart_.y, mouse.y)),
                          ImVec2(std::max(dragStart_.x, mouse.x), std::max(dragStart_.y, mouse.y)), color(Role::Accent, 0.9f));
        }
    }
    if (ImGui::IsItemDeactivated()) {
        if (drag_ == Drag::Box && std::fabs(mouse.x - dragStart_.x) < 3 && std::fabs(mouse.y - dragStart_.y) < 3) {
            result.clicked = true;
            result.clickedX = static_cast<float>(axis.time(mouse.x));
        } else if (drag_ == Drag::Box) {
            const auto [x0, x1] = std::minmax({static_cast<float>(axis.time(dragStart_.x)), static_cast<float>(axis.time(mouse.x))});
            const auto [y0, y1] = std::minmax({fromScreenY(dragStart_.y), fromScreenY(mouse.y)});
            for (const Curve& c : curves)
                for (int k = 0; k < c.keyCount; ++k) {
                    const Key key = c.key(k);
                    const float y = shown(c, key.y);
                    if (const CurveKeyRef ref{c.track, c.curve, k}; key.x >= x0 && key.x <= x1 && y >= y0 && y <= y1 && !contains(selection, ref))
                        selection.push_back(ref);
                }
        }
        result.finished = edited_;
        edited_ = false;
        drag_ = Drag::None;
    }
    return result;
}

// ============================================================================ levels

float toDb(float linear) { return linear <= 1e-6f ? -120.0f : 20.0f * std::log10(linear); }

// Like a console: the top 18 dB of the range take half the height, what is below the rest.
float dbToHeight(float db, float minDb, float maxDb) {
    if (db <= minDb) return 0.0f;
    if (db >= maxDb) return 1.0f;
    const float knee = maxDb - 18.0f;
    if (knee <= minDb) return (db - minDb) / (maxDb - minDb);
    if (db >= knee) return 0.5f + 0.5f * (db - knee) / (maxDb - knee);
    return 0.5f * (db - minDb) / (knee - minDb);
}

float heightToDb(float height, float minDb, float maxDb) {
    height = std::clamp(height, 0.0f, 1.0f);
    const float knee = maxDb - 18.0f;
    if (knee <= minDb) return minDb + height * (maxDb - minDb);
    if (height >= 0.5f) return knee + (height - 0.5f) * 2.0f * (maxDb - knee);
    return minDb + height * 2.0f * (knee - minDb);
}

void levelMeter(const char* id, const float* peak, const float* rms, int channels, bool clipped, ImVec2 size, float gainReductionDb, float minDb, float maxDb) {
    ImGui::PushID(id);
    channels = std::clamp(channels, 1, 2);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##meter", size);
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID latchId = ImGui::GetID("clipLatch");
    if (clipped) storage->SetBool(latchId, true);
    if (ImGui::IsItemClicked()) storage->SetBool(latchId, false);
    const bool latched = storage->GetBool(latchId, false);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float lamp = std::min(6.0f, size.y * 0.06f);
    const float reductionWidth = gainReductionDb < -0.05f ? std::max(2.0f, size.x * 0.18f) : 0.0f;
    const float barsWidth = size.x - reductionWidth - (reductionWidth > 0.0f ? 1.0f : 0.0f);
    const float gap = channels > 1 ? 1.0f : 0.0f;
    const float barWidth = (barsWidth - gap * static_cast<float>(channels - 1)) / static_cast<float>(channels);
    const float top = p0.y + lamp + 1.0f, bottom = p0.y + size.y;
    const float zero = bottom - dbToHeight(0.0f, minDb, maxDb) * (bottom - top);
    const float warn = bottom - dbToHeight(-12.0f, minDb, maxDb) * (bottom - top);
    for (int c = 0; c < channels; ++c) {
        const float x0 = p0.x + static_cast<float>(c) * (barWidth + gap), x1 = x0 + barWidth;
        dl->AddRectFilled(ImVec2(x0, p0.y), ImVec2(x1, p0.y + lamp), color(latched ? Role::MeterHigh : Role::MeterBack));
        dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), color(Role::MeterBack));
        const float level = bottom - dbToHeight(toDb(rms[c]), minDb, maxDb) * (bottom - top);
        // the bar in three colors: safe, close to full scale, over it
        if (level < bottom) dl->AddRectFilled(ImVec2(x0, std::max(level, warn)), ImVec2(x1, bottom), color(Role::MeterLow));
        if (level < warn) dl->AddRectFilled(ImVec2(x0, std::max(level, zero)), ImVec2(x1, warn), color(Role::MeterMid));
        if (level < zero) dl->AddRectFilled(ImVec2(x0, level), ImVec2(x1, zero), color(Role::MeterHigh));
        const float peakDb = toDb(peak[c]);
        if (peakDb > minDb) {
            const float y = bottom - dbToHeight(peakDb, minDb, maxDb) * (bottom - top);
            dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), color(peakDb > 0.0f ? Role::MeterHigh : peakDb > -12.0f ? Role::MeterMid : Role::MeterLow), 1.5f);
        }
    }
    if (reductionWidth > 0.0f) {
        const float x0 = p0.x + size.x - reductionWidth;
        dl->AddRectFilled(ImVec2(x0, top), ImVec2(p0.x + size.x, bottom), color(Role::MeterBack));
        const float amount = std::clamp(-gainReductionDb / 24.0f, 0.0f, 1.0f);  // the whole height = 24 dB
        dl->AddRectFilled(ImVec2(x0, top), ImVec2(p0.x + size.x, top + amount * (bottom - top)), color(Role::Warn));
    }
    dl->AddLine(ImVec2(p0.x, zero), ImVec2(p0.x + barsWidth, zero), color(Role::TextDim, 0.6f));
    if (ImGui::IsItemHovered()) {
        float loudest = 0.0f;
        for (int c = 0; c < channels; ++c) loudest = std::max(loudest, peak[c]);
        char text[96];
        if (gainReductionDb < -0.05f) std::snprintf(text, sizeof(text), "%.1f dB   (%.1f dB)", toDb(loudest), gainReductionDb);
        else std::snprintf(text, sizeof(text), "%.1f dB", toDb(loudest));
        ImGui::SetTooltip("%s", loudest <= 1e-6f ? "-inf dB" : text);
    }
    ImGui::PopID();
}

bool fader(const char* id, float* db, ImVec2 size, float minDb, float maxDb, float resetDb) {
    ImGui::PushID(id);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID typingId = ImGui::GetID("typing");
    bool changed = false;
    if (storage->GetBool(typingId, false)) {  // Ctrl+click: a number field in its place
        ImGui::SetNextItemWidth(size.x);
        ImGui::SetKeyboardFocusHere();
        float v = *db;
        if (ImGui::InputFloat("##type", &v, 0.0f, 0.0f, "%.1f", ImGuiInputTextFlags_EnterReturnsTrue)) {
            *db = std::clamp(v, -80.0f, maxDb);
            changed = true;
            storage->SetBool(typingId, false);
        } else if (ImGui::IsItemDeactivated()) {
            storage->SetBool(typingId, false);
        }
        ImGui::Dummy(ImVec2(size.x, std::max(0.0f, size.y - ImGui::GetFrameHeightWithSpacing())));
        ImGui::PopID();
        return changed;
    }
    ImGui::InvisibleButton("##fader", size);
    const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float grabHeight = std::max(10.0f, ImGui::GetFontSize() * 0.75f);
    const float top = p0.y + grabHeight * 0.5f, bottom = p0.y + size.y - grabHeight * 0.5f;
    const float centre = p0.x + size.x * 0.5f;
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *db = resetDb;
        changed = true;
    } else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::GetIO().KeyCtrl) {
        storage->SetBool(typingId, true);
    } else if (active && bottom > top) {
        const float height = (bottom - ImGui::GetIO().MousePos.y) / (bottom - top);
        float v = heightToDb(height, minDb, maxDb);
        if (height <= 0.0f) v = -80.0f;  // the bottom is silence
        else v = std::round(v * 10.0f) / 10.0f;
        if (std::fabs(v) < 0.25f) v = 0.0f;  // a detent at 0 dB
        if (v != *db) {
            *db = v;
            changed = true;
        }
    }
    // the slot, the scale's marks, the grab
    dl->AddRectFilled(ImVec2(centre - 2.0f, top), ImVec2(centre + 2.0f, bottom), color(Role::MeterBack), rounding(Shape::Grab));
    for (float mark : {12.0f, 6.0f, 0.0f, -6.0f, -12.0f, -24.0f, -48.0f}) {
        if (mark > maxDb || mark < minDb) continue;
        const float y = bottom - dbToHeight(mark, minDb, maxDb) * (bottom - top);
        dl->AddLine(ImVec2(centre - (mark == 0.0f ? 9.0f : 6.0f), y), ImVec2(centre + (mark == 0.0f ? 9.0f : 6.0f), y),
                    color(mark == 0.0f ? Role::Text : Role::TextDim, mark == 0.0f ? 0.9f : 0.5f));
    }
    const float y = bottom - dbToHeight(*db, minDb, maxDb) * (bottom - top);
    const float half = std::min(size.x * 0.5f - 1.0f, 12.0f);
    dl->AddRectFilled(ImVec2(centre - half, y - grabHeight * 0.5f), ImVec2(centre + half, y + grabHeight * 0.5f),
                      ImGui::GetColorU32(active ? ImGuiCol_SliderGrabActive : hovered ? ImGuiCol_ButtonHovered : ImGuiCol_SliderGrab), rounding(Shape::Grab));
    dl->AddLine(ImVec2(centre - half + 2.0f, y), ImVec2(centre + half - 2.0f, y), color(Role::Handle, 0.9f));
    if (hovered || active) {
        if (*db <= -79.9f) ImGui::SetTooltip("-inf dB");
        else ImGui::SetTooltip("%+.1f dB", *db);
    }
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor::ui
