#include "KeyboardUi.h"

#include <algorithm>
#include <cmath>

#include "NotesUi.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"

namespace me::editor::audioui {

namespace {

struct ComputerKey {
    ImGuiKey key;
    int semitone;  // from the lower row's C
    const char* label;
};
const ComputerKey kComputerKeys[] = {
    {ImGuiKey_Z, 0, "Z"},   {ImGuiKey_S, 1, "S"},   {ImGuiKey_X, 2, "X"},   {ImGuiKey_D, 3, "D"},   {ImGuiKey_C, 4, "C"},   {ImGuiKey_V, 5, "V"},   {ImGuiKey_G, 6, "G"},
    {ImGuiKey_B, 7, "B"},   {ImGuiKey_H, 8, "H"},   {ImGuiKey_N, 9, "N"},   {ImGuiKey_J, 10, "J"},  {ImGuiKey_M, 11, "M"},  {ImGuiKey_Q, 12, "Q"},  {ImGuiKey_2, 13, "2"},
    {ImGuiKey_W, 14, "W"},  {ImGuiKey_3, 15, "3"},  {ImGuiKey_E, 16, "E"},  {ImGuiKey_R, 17, "R"},  {ImGuiKey_5, 18, "5"},  {ImGuiKey_T, 19, "T"},  {ImGuiKey_6, 20, "6"},
    {ImGuiKey_Y, 21, "Y"},  {ImGuiKey_7, 22, "7"},  {ImGuiKey_U, 23, "U"},  {ImGuiKey_I, 24, "I"},  {ImGuiKey_9, 25, "9"},  {ImGuiKey_O, 26, "O"},  {ImGuiKey_0, 27, "0"},
    {ImGuiKey_P, 28, "P"},
};

bool black(int key) {
    const int n = key % 12;
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

}  // namespace

std::vector<KeyPress> keyboard(const char* id, KeyboardView& view, ImVec2 size, bool focused, const std::vector<int>& sounding, const std::function<std::string(int)>& name) {
    std::vector<KeyPress> out;
    const ImGuiIO& io = ImGui::GetIO();
    const float fs = ImGui::GetFontSize();
    // the keys shown: whole octaves around the computer's two rows, as many as fit
    const float whiteW = std::clamp(size.x / 29.0f, fs * 1.1f, fs * 2.2f);
    const int whites = std::max(7, static_cast<int>(size.x / whiteW));
    const int octaves = std::max(1, whites / 7);
    const int low = std::clamp((view.octave + 1) * 12 - std::max(0, (octaves - 2) / 2) * 12, 0, 120);
    const ImVec2 p0 = ImGui::GetCursorScreenPos(), p1(p0.x + size.x, p0.y + size.y);
    ImGui::InvisibleButton(id, size);
    const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, p1, true);
    struct Rect {
        int key;
        ImVec2 a, b;
    };
    std::vector<Rect> whiteKeys, blackKeys;
    float x = p0.x;
    for (int key = low; key <= 127 && x < p1.x; ++key) {
        if (black(key)) {
            blackKeys.push_back({key, ImVec2(x - whiteW * 0.3f, p0.y), ImVec2(x + whiteW * 0.3f, p0.y + size.y * 0.62f)});
        } else {
            whiteKeys.push_back({key, ImVec2(x, p0.y), ImVec2(x + whiteW, p1.y)});
            x += whiteW;
        }
    }
    int under = -1;
    float depth = 0.0f;
    auto look = [&](const std::vector<Rect>& keys) {
        for (const Rect& r : keys)
            if (io.MousePos.x >= r.a.x && io.MousePos.x < r.b.x && io.MousePos.y >= r.a.y && io.MousePos.y < r.b.y) under = r.key, depth = (io.MousePos.y - r.a.y) / (r.b.y - r.a.y);
    };
    look(whiteKeys);
    look(blackKeys);
    auto press = [&](int key, int by, int velocity) {
        if (view.held.count(key)) return;
        view.held[key] = by;
        out.push_back({key, std::clamp(velocity, 1, 127)});
    };
    auto release = [&](auto&& gone) {
        for (auto it = view.held.begin(); it != view.held.end();) {
            if (gone(it->first, it->second)) out.push_back({it->first, 0}), it = view.held.erase(it);
            else ++it;
        }
    };
    release([&](int key, int by) { return by == -1 ? !active || key != under : !focused || io.WantTextInput || !ImGui::IsKeyDown(static_cast<ImGuiKey>(by)); });
    if (active && under >= 0) press(under, -1, static_cast<int>(40.0f + 87.0f * std::clamp(depth, 0.0f, 1.0f)));
    const bool typing = !focused || io.WantTextInput || io.KeyCtrl || io.KeyAlt || io.KeySuper || !view.computerKeys;
    if (!typing)
        for (const ComputerKey& k : kComputerKeys) {
            const int key = (view.octave + 1) * 12 + k.semitone;
            if (key <= 127 && ImGui::IsKeyPressed(k.key, false)) press(key, k.key, view.velocity);
        }
    auto draw = [&](const Rect& r, bool isBlack) {
        const bool down = view.held.count(r.key) || std::find(sounding.begin(), sounding.end(), r.key) != sounding.end();
        const ImU32 fill = down ? ui::color(ui::Role::Accent) : isBlack ? ui::color(ui::Role::OnSignal) : ui::color(ui::Role::OnFill, r.key == under && hovered ? 0.85f : 1.0f);
        dl->AddRectFilled(r.a, ImVec2(r.b.x - 1.0f, r.b.y), fill, ImGui::GetStyle().FrameRounding, ImDrawFlags_RoundBottom);
        dl->AddRect(r.a, ImVec2(r.b.x - 1.0f, r.b.y), ui::color(ui::Role::Outline), ImGui::GetStyle().FrameRounding, 1.0f, ImDrawFlags_RoundBottom);
        const ImU32 ink = ui::color(down || isBlack ? ui::Role::OnFill : ui::Role::OnSignal, isBlack && !down ? 0.7f : 1.0f);  // a piano's keys, in every theme
        std::string label;
        if (view.computerKeys)
            for (const ComputerKey& k : kComputerKeys)
                if ((view.octave + 1) * 12 + k.semitone == r.key) label = k.label;
        if (!label.empty()) dl->AddText(ImVec2((r.a.x + r.b.x - ImGui::CalcTextSize(label.c_str()).x) * 0.5f, r.b.y - fs * (isBlack ? 1.2f : 2.2f)), ink, label.c_str());
        if (!isBlack && r.key % 12 == 0) dl->AddText(ImVec2(r.a.x + 3.0f, r.b.y - fs * 1.15f), ink, noteName(r.key).c_str());
    };
    for (const Rect& r : whiteKeys) draw(r, false);
    for (const Rect& r : blackKeys) draw(r, true);
    dl->PopClipRect();
    if (hovered && !active && under >= 0) {
        const std::string own = name ? name(under) : std::string();
        ImGui::SetTooltip("%s", (own.empty() ? noteName(under) : noteName(under) + "  " + own).c_str());
    }
    return out;
}

void keyboardControls(KeyboardView& view) {
    UndoService::Ignore playing;
    const float fs = ImGui::GetFontSize();
    if (ui::iconButton("octaveDown", ui::Icon::Minus, tr("An octave lower"))) view.octave = std::max(-1, view.octave - 1);
    ImGui::SameLine(0, 4);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(trf("Octave {}", view.octave).c_str());
    ImGui::SameLine(0, 4);
    if (ui::iconButton("octaveUp", ui::Icon::Plus, tr("An octave higher"))) view.octave = std::min(8, view.octave + 1);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Computer keys play"), &view.computerKeys);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("While this window has the focus: Z S X D C V G B H N J M is an octave, Q 2 W 3 E R 5 T 6 Y 7 U the one above."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(fs * 7);
    ImGui::SliderInt("##keyVelocity", &view.velocity, 1, 127, tr("Velocity %d"));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How hard the computer's keys strike. With the mouse: lower on a key is harder."));
}

}  // namespace me::editor::audioui
