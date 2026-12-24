#include "NotesUi.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <imgui.h>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor::audioui {

using namespace me::audio;

namespace {

bool blackKey(int key) {
    const int n = key % 12;
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

double snapBeat(double beat, double grid) { return grid > 0.0 ? std::round(beat / grid) * grid : beat; }

void sortNotes(AudioPattern& p, NotesView& view) {
    // keep the selection on the same notes
    std::vector<std::pair<PatternNote, bool>> all;
    for (size_t i = 0; i < p.notes.size(); ++i) all.emplace_back(p.notes[i], view.selected.count(static_cast<int>(i)) != 0);
    std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first.start < b.first.start; });
    view.selected.clear();
    for (size_t i = 0; i < all.size(); ++i) {
        p.notes[i] = all[i].first;
        if (all[i].second) view.selected.insert(static_cast<int>(i));
    }
}

const char* const kGridNames[] = {TR_NOOP("1 beat"), TR_NOOP("1/2 beat"), TR_NOOP("1/4 beat"), TR_NOOP("1/8 beat"), TR_NOOP("Beat triplet"), TR_NOOP("1/2 triplet")};
const double kGrids[] = {1.0, 0.5, 0.25, 0.125, 1.0 / 3.0, 1.0 / 6.0};

}  // namespace

std::string noteName(int key) {
    static const char* const kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    char text[8];
    std::snprintf(text, sizeof(text), "%s%d", kNames[((key % 12) + 12) % 12], key / 12 - 1);
    return text;
}

bool notesEditor(AudioPattern& pattern, NotesView& view, const NotesContext& ctx) {
    const float fs = ImGui::GetFontSize();
    const ImGuiIO& io = ImGui::GetIO();
    bool changed = false;
    // ---- the toolbar: length, grid, length of new notes, velocity, piano roll / steps
    ImGui::SetNextItemWidth(fs * 5);
    float length = pattern.length;
    if (ImGui::DragFloat(tr("Length (beats)"), &length, 0.25f, 0.25f, 512.0f, "%.2f")) pattern.length = std::max(0.25f, std::round(length * 4.0f) / 4.0f), changed = true;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(fs * 6);
    int grid = 2;
    for (int k = 0; k < 6; ++k)
        if (std::fabs(view.grid - kGrids[k]) < 1e-6) grid = k;
    if (ImGui::BeginCombo(tr("Grid"), tr(kGridNames[grid]))) {
        for (int k = 0; k < 6; ++k)
            if (ImGui::Selectable(tr(kGridNames[k]), k == grid)) view.grid = kGrids[k], view.noteLength = static_cast<float>(kGrids[k]);
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(fs * 5);
    ImGui::SliderInt(tr("Velocity"), &view.velocity, 1, 127);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Of the notes you draw (drag the bars in the lane below to change one)."));
    ImGui::SameLine();
    if (ui::button(view.steps ? tr("Piano roll") : tr("Steps"), ui::Icon::None,
                   view.steps ? tr("Back to the piano roll") : tr("A step sequencer: a row per key, a cell per grid step (drums)")))
        view.steps = !view.steps;
    if (!view.selected.empty()) {
        ImGui::SameLine();
        if (ui::button(tr("Remove"), ui::Icon::Close, tr("Remove the selected notes (Delete)"))) {
            std::vector<PatternNote> kept;
            for (size_t i = 0; i < pattern.notes.size(); ++i)
                if (!view.selected.count(static_cast<int>(i))) kept.push_back(pattern.notes[i]);
            pattern.notes = kept;
            view.selected.clear();
            changed = true;
        }
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float keysW = fs * 3.5f;
    const float velH = view.steps ? 0.0f : fs * 3.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float gridW = std::max(fs * 10, avail.x - keysW);
    const float gridH = std::max(fs * 6, avail.y - velH - 4.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!view.fitted) {  // the whole pattern across, around its notes
        view.pxPerBeat = std::clamp(gridW / std::max(1.0f, pattern.length), 12.0f, 400.0f);
        if (!pattern.notes.empty()) {
            int hi = 0;
            for (const PatternNote& n : pattern.notes) hi = std::max(hi, n.key);
            view.scrollKey = static_cast<float>(std::min(127, hi + 4));
        }
        view.fitted = true;
    }

    // ================================================================ step sequencer
    if (view.steps) {
        std::vector<int> rows = ctx.stepKeys;
        if (rows.empty()) {
            for (const PatternNote& n : pattern.notes)
                if (std::find(rows.begin(), rows.end(), n.key) == rows.end()) rows.push_back(n.key);
            for (int k : {36, 38, 42, 46, 49, 51})  // General MIDI drums when there is nothing yet
                if (rows.size() < 6 && std::find(rows.begin(), rows.end(), k) == rows.end()) rows.push_back(k);
            std::sort(rows.begin(), rows.end(), std::greater<int>());
        }
        const int steps = std::max(1, static_cast<int>(std::lround(pattern.length / view.grid)));
        const float cellW = std::max(10.0f, gridW / steps), cellH = std::min(fs * 1.6f, std::max(fs, gridH / std::max<size_t>(1, rows.size())));
        for (size_t r = 0; r < rows.size(); ++r) {
            const int key = rows[r];
            const float y = origin.y + r * cellH;
            const std::string name = ctx.keyName ? ctx.keyName(key) : std::string();
            dl->AddText(ImVec2(origin.x + 2, y + (cellH - fs) * 0.5f), ui::color(ui::Role::Text), (name.empty() ? noteName(key) : name).c_str());
            for (int s = 0; s < steps; ++s) {
                const double beat = s * view.grid;
                int found = -1;
                for (size_t i = 0; i < pattern.notes.size(); ++i)
                    if (pattern.notes[i].key == key && std::fabs(pattern.notes[i].start - beat) < view.grid * 0.5) found = static_cast<int>(i);
                const ImVec2 c0(origin.x + keysW + s * cellW + 1, y + 1), c1(c0.x + cellW - 2, y + cellH - 2);
                const bool barStart = std::fmod(beat, static_cast<double>(std::max(1, ctx.beatsPerBar))) < 1e-6;
                const bool beatStart = std::fmod(beat, 1.0) < 1e-6;
                ImU32 bg = ui::color(barStart ? ui::Role::LaneAlt : ui::Role::Lane, beatStart ? 1.0f : 0.6f);
                if (found >= 0) bg = ui::seriesColor(static_cast<int>(r), 0.3f + 0.7f * pattern.notes[static_cast<size_t>(found)].velocity / 127.0f);
                dl->AddRectFilled(c0, c1, bg, ui::rounding(ui::Shape::Frame));
                if (ctx.playhead >= 0.0f && ctx.playhead >= beat && ctx.playhead < beat + view.grid) dl->AddRect(c0, c1, ui::color(ui::Role::Playhead), 0.0f, 2.0f);
                ImGui::SetCursorScreenPos(c0);
                ImGui::PushID(static_cast<int>(r * 4096 + s));
                ImGui::InvisibleButton("cell", ImVec2(std::max(1.0f, c1.x - c0.x), std::max(1.0f, c1.y - c0.y)));
                if (ImGui::IsItemClicked()) {
                    if (found >= 0) {
                        pattern.notes.erase(pattern.notes.begin() + found);
                    } else {
                        pattern.notes.push_back({key, static_cast<float>(beat), static_cast<float>(view.grid), view.velocity});
                        if (ctx.audition) ctx.audition(key, view.velocity);
                    }
                    view.selected.clear();
                    sortNotes(pattern, view);
                    changed = true;
                }
                ImGui::PopID();
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + rows.size() * cellH + 4));
        ImGui::TextDisabled("%s", tr("Click a cell to switch the step on or off. Rows: the keys of the pattern (a drum kit's sounds)."));
        return changed;
    }

    // ================================================================ piano roll
    const ImVec2 g0(origin.x + keysW, origin.y), g1(g0.x + gridW, g0.y + gridH);
    const float rowH = std::max(6.0f, view.rowHeight);
    auto keyY = [&](int key) { return g0.y + (view.scrollKey - static_cast<float>(key)) * rowH; };
    const float scrollX = view.origin;
    auto xOf = [&](double beat) { return g0.x + static_cast<float>(beat) * view.pxPerBeat - scrollX; };
    // the keyboard
    dl->PushClipRect(ImVec2(origin.x, g0.y), ImVec2(g1.x, g1.y), true);
    for (int key = std::min(127, static_cast<int>(view.scrollKey) + 1); key >= 0; --key) {
        const float y = keyY(key);
        if (y > g1.y) break;
        if (y + rowH < g0.y) continue;
        const bool black = blackKey(key);
        dl->AddRectFilled(ImVec2(origin.x, y), ImVec2(origin.x + keysW - 2, y + rowH - 1), ui::color(black ? ui::Role::OnSignal : ui::Role::OnFill));
        dl->AddRectFilled(ImVec2(g0.x, y), ImVec2(g1.x, y + rowH), ui::color(black ? ui::Role::LaneAlt : ui::Role::Lane, 0.8f));
        if (key % 12 == 0 || rowH >= fs * 0.95f) {
            const std::string name = ctx.keyName ? ctx.keyName(key) : std::string();
            const std::string label = name.empty() ? noteName(key) : name;
            dl->AddText(nullptr, std::min(fs, rowH), ImVec2(origin.x + 3, y), ui::color(black ? ui::Role::OnFill : ui::Role::OnSignal), label.c_str());
        }
    }
    // beats and bars
    for (double b = 0.0; b <= pattern.length + 1e-6; b += 1.0) {
        const float x = xOf(b);
        if (x < g0.x || x > g1.x) continue;
        const bool bar = std::fmod(b, static_cast<double>(std::max(1, ctx.beatsPerBar))) < 1e-6;
        dl->AddLine(ImVec2(x, g0.y), ImVec2(x, g1.y), ui::color(bar ? ui::Role::GridMajor : ui::Role::Grid));
    }
    if (view.grid < 1.0 && view.pxPerBeat * view.grid >= 8.0)
        for (double b = 0.0; b <= pattern.length; b += view.grid) {
            const float x = xOf(b);
            if (x >= g0.x && x <= g1.x && std::fmod(b, 1.0) > 1e-6) dl->AddLine(ImVec2(x, g0.y), ImVec2(x, g1.y), ui::color(ui::Role::Grid, 0.4f));
        }
    // past the pattern's end: dimmed
    if (xOf(pattern.length) < g1.x) dl->AddRectFilled(ImVec2(std::max(g0.x, xOf(pattern.length)), g0.y), g1, ui::color(ui::Role::Shade, 0.5f));
    // the notes
    int hovered = -1, hoveredKind = 1;
    const ImVec2 mouse = io.MousePos;
    for (size_t i = 0; i < pattern.notes.size(); ++i) {
        const PatternNote& n = pattern.notes[i];
        const float x0 = xOf(n.start), x1 = std::max(x0 + 4.0f, xOf(n.start + n.length)), y = keyY(n.key);
        const bool sel = view.selected.count(static_cast<int>(i)) != 0;
        dl->AddRectFilled(ImVec2(x0, y + 1), ImVec2(x1, y + rowH - 1), ui::color(ui::Role::Accent, 0.35f + 0.65f * n.velocity / 127.0f), ui::rounding(ui::Shape::Frame));
        dl->AddRect(ImVec2(x0, y + 1), ImVec2(x1, y + rowH - 1), ui::color(sel ? ui::Role::Selection : ui::Role::Outline), ui::rounding(ui::Shape::Frame),
                    sel ? 2.0f : 1.0f);
        if (mouse.x >= x0 && mouse.x <= x1 && mouse.y >= y && mouse.y < y + rowH) {
            hovered = static_cast<int>(i);
            hoveredKind = mouse.x >= x1 - 5.0f ? 2 : 1;
        }
    }
    if (ctx.playhead >= 0.0f) {
        const float x = xOf(ctx.playhead);
        dl->AddLine(ImVec2(x, g0.y), ImVec2(x, g1.y), ui::color(ui::Role::Playhead), 1.5f);
    }
    dl->PopClipRect();
    // input over the grid
    ImGui::SetCursorScreenPos(g0);
    ImGui::InvisibleButton("roll", ImVec2(gridW, gridH), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool hover = ImGui::IsItemHovered();
    const double mouseBeat = std::max(0.0, static_cast<double>((mouse.x - g0.x + scrollX) / view.pxPerBeat));
    const int mouseKey = std::clamp(static_cast<int>(std::floor(view.scrollKey - (mouse.y - g0.y) / rowH)) + 1, 0, 127);
    if (hover) {
        if (hovered >= 0 && hoveredKind == 2) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (io.MouseWheel != 0.0f) {
            if (io.KeyCtrl) {  // zoom in time at the cursor
                const double at = mouseBeat;
                view.pxPerBeat = std::clamp(view.pxPerBeat * (io.MouseWheel > 0 ? 1.2f : 1.0f / 1.2f), 8.0f, 800.0f);
                view.origin = std::max(0.0f, static_cast<float>(at * view.pxPerBeat) - (mouse.x - g0.x));
            } else if (io.KeyShift) {
                view.origin = std::max(0.0f, view.origin - io.MouseWheel * view.pxPerBeat);
            } else {
                view.scrollKey = std::clamp(view.scrollKey + io.MouseWheel * 3.0f, 10.0f, 127.0f);
            }
        }
    }
    const bool snapping = !io.KeyShift;
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        if (hovered >= 0) {
            if (io.KeyCtrl) {
                if (view.selected.count(hovered)) view.selected.erase(hovered);
                else view.selected.insert(hovered);
            } else if (!view.selected.count(hovered)) {
                view.selected = {hovered};
            }
            view.drag = hovered;
            view.dragKind = hoveredKind;
        } else {  // a new note where the click is
            PatternNote n;
            n.key = mouseKey;
            n.start = static_cast<float>(snapping ? std::floor(mouseBeat / view.grid + 1e-6) * view.grid : mouseBeat);
            n.length = view.noteLength;
            n.velocity = view.velocity;
            pattern.notes.push_back(n);
            view.selected = {static_cast<int>(pattern.notes.size()) - 1};
            view.drag = static_cast<int>(pattern.notes.size()) - 1;
            view.dragKind = 2;  // dragging on sets its length
            if (ctx.audition) ctx.audition(n.key, n.velocity);
            changed = true;
        }
        view.grabBeat = static_cast<float>(mouseBeat);
        view.grabKey = mouseKey;
        view.originNotes = pattern.notes;
    }
    if (ImGui::IsItemActive() && view.drag >= 0 && view.drag < static_cast<int>(pattern.notes.size()) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f)) {
        const double dBeat = mouseBeat - view.grabBeat;
        if (view.dragKind == 1) {
            const int dKey = mouseKey - view.grabKey;
            const PatternNote& grabbed = view.originNotes[static_cast<size_t>(view.drag)];
            const double newStart = snapping ? snapBeat(grabbed.start + dBeat, view.grid) : grabbed.start + dBeat;
            const double delta = newStart - grabbed.start;
            for (int i : view.selected) {
                if (i >= static_cast<int>(pattern.notes.size()) || i >= static_cast<int>(view.originNotes.size())) continue;
                const PatternNote& o = view.originNotes[static_cast<size_t>(i)];
                pattern.notes[static_cast<size_t>(i)].start = static_cast<float>(std::max(0.0, o.start + delta));
                pattern.notes[static_cast<size_t>(i)].key = std::clamp(o.key + dKey, 0, 127);
            }
            if (dKey != 0 && ctx.audition && ImGui::IsMouseDragging(ImGuiMouseButton_Left) && mouseKey != view.lastHeard) {
                ctx.audition(pattern.notes[static_cast<size_t>(view.drag)].key, pattern.notes[static_cast<size_t>(view.drag)].velocity);
                view.lastHeard = mouseKey;
            }
        } else if (view.dragKind == 2) {
            PatternNote& n = pattern.notes[static_cast<size_t>(view.drag)];
            const double end = snapping ? std::max(n.start + view.grid, snapBeat(mouseBeat, view.grid)) : std::max(n.start + 1.0 / 64.0, mouseBeat);
            n.length = static_cast<float>(end - n.start);
            view.noteLength = n.length;
        }
        changed = true;
    }
    if (ImGui::IsItemDeactivated() && view.drag >= 0) {
        view.drag = -1;
        sortNotes(pattern, view);
        changed = true;
    }
    if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hovered >= 0) {
        pattern.notes.erase(pattern.notes.begin() + hovered);
        view.selected.clear();
        changed = true;
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !io.WantTextInput && !view.selected.empty() &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        std::vector<PatternNote> kept;
        for (size_t i = 0; i < pattern.notes.size(); ++i)
            if (!view.selected.count(static_cast<int>(i))) kept.push_back(pattern.notes[i]);
        pattern.notes = kept;
        view.selected.clear();
        changed = true;
    }
    if (hover && hovered < 0) ImGui::SetTooltip("%s", trf("{}  beat {:.2f}", noteName(mouseKey), mouseBeat + 1.0).c_str());
    // ---- velocities
    const ImVec2 v0(g0.x, g1.y + 4.0f), v1(g1.x, g1.y + 4.0f + velH - 4.0f);
    dl->AddRectFilled(v0, v1, ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
    dl->AddText(ImVec2(origin.x + 2, v0.y), ui::color(ui::Role::TextDim), tr("Velocity"));
    dl->PushClipRect(v0, v1, true);
    for (size_t i = 0; i < pattern.notes.size(); ++i) {
        const PatternNote& n = pattern.notes[i];
        const float x = xOf(n.start), h = (v1.y - v0.y - 2) * n.velocity / 127.0f;
        const bool sel = view.selected.count(static_cast<int>(i)) != 0;
        dl->AddRectFilled(ImVec2(x, v1.y - h), ImVec2(x + 4.0f, v1.y), ui::color(sel ? ui::Role::Selection : ui::Role::Accent));
    }
    dl->PopClipRect();
    ImGui::SetCursorScreenPos(v0);
    ImGui::InvisibleButton("velocity", ImVec2(std::max(1.0f, v1.x - v0.x), std::max(1.0f, v1.y - v0.y)));
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        // the note nearest the mouse (on its start) takes the height as its velocity
        int best = -1;
        float bestD = 8.0f;
        for (size_t i = 0; i < pattern.notes.size(); ++i) {
            const float d = std::fabs(mouse.x - xOf(pattern.notes[i].start) - 2.0f);
            if (d < bestD) bestD = d, best = static_cast<int>(i);
        }
        if (best >= 0) {
            pattern.notes[static_cast<size_t>(best)].velocity = std::clamp(static_cast<int>((v1.y - mouse.y) / (v1.y - v0.y - 2) * 127.0f), 1, 127);
            changed = true;
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Drag a bar up or down: that note's velocity."));
    ImGui::SetCursorScreenPos(ImVec2(origin.x, v1.y + 2));
    ImGui::Dummy(ImVec2(0, 0));  // (ImGui wants an item after a moved cursor)
    return changed;
}

}  // namespace me::editor::audioui
