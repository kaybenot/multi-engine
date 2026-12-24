// The curves of clips in the shared curve view (editor/ClipCurves.h), as the Animation window and Animation Studio edit
// them: real clips shown and touched with a mouse, tangents, weights, locked tracks.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "ClipCurves.h"
#include "me/testing/Check.h"

using namespace me;
using namespace me::anim;
using namespace me::editor;
namespace fs = std::filesystem;

namespace {

// A curve view over a clip with a mouse. The canvas is 1000 x 416: 400 pixels of values between its pads.
struct View {
    ClipSource& clip;
    ui::CurveView view;
    TimelineView axis;
    std::vector<ui::CurveKeyRef> selection;
    std::vector<std::pair<int, int>> only;  // track and curve; empty: all of them
    ui::CurveView::Result last;
    const ImVec2 origin{100, 100}, size{1000, 416};

    void frame(ImVec2 mouse, bool down, bool alt = false) {
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Alt, alt);
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("clip", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
        axis.place(origin, ImVec2(origin.x + size.x, origin.y + size.y), 0.0, clip.length);
        std::vector<ui::CurveView::Curve> shown;
        for (size_t t = 0; t < clip.tracks.size(); ++t)
            for (size_t c = 0; c < clip.tracks[t].curves.size(); ++c) {
                const std::pair<int, int> at{static_cast<int>(t), static_cast<int>(c)};
                if (clip.tracks[t].curves[c].empty() || (!only.empty() && std::find(only.begin(), only.end(), at) == only.end())) continue;
                shown.push_back(clipCurve(clip.tracks[t], at.first, at.second));
            }
        const ui::CurveView::Edit edit = clipCurveEdit(clip, [this](float t) { return std::round(t * clip.sampleRate) / clip.sampleRate; });
        last = view.draw("canvas", axis, clip.length, shown, selection, edit, origin, size);
        ImGui::End();
        ImGui::EndFrame();
    }
    void drag(ImVec2 from, ImVec2 to, bool alt = false) {
        frame(from, false, alt);
        frame(from, true, alt);
        frame(ImVec2((from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f), true, alt);
        frame(to, true, alt);
        frame(to, false, alt);
    }
    ImVec2 at(float time, float value) const {
        const float top = view.valueAt(origin.y + 8), bottom = view.valueAt(origin.y + 408);
        return ImVec2(axis.x(time), origin.y + 408 - (value - bottom) / (top - bottom) * 400.0f);
    }
};

ClipSource oneCurve() {
    ClipSource clip;
    clip.length = 4.0f;
    clip.sampleRate = 30.0f;
    SourceTrack track;
    track.bone = "Arm";
    track.channel = BoneChannel::Rotation;
    track.curves.resize(3);
    for (const auto& [t, v] : {std::pair{0.0f, 0.0f}, {1.01f, 40.0f}, {2.0f, 10.0f}, {4.0f, 90.0f}}) track.curves[0].setKey(t, v);
    clip.tracks.push_back(std::move(track));
    return clip;
}

// The clips that come with the packages: showing them changes nothing, and what is drawn is what plays.
void testClipsStayAsTheyAre() {
    size_t clips = 0, curves = 0, different = 0;
    for (const auto& e : fs::recursive_directory_iterator(fs::path(ME_SOURCE_DIR) / "packages")) {
        if (e.path().extension() != ".clip") continue;
        ClipSource clip;
        CHECK(readClipSource(e.path(), clip));
        ++clips;
        const nlohmann::json before = clip.toJson();
        View v{clip};
        v.frame(ImVec2(0, 0), false);
        v.drag(ImVec2(105, 105), ImVec2(1095, 510));  // selects every key
        CHECK(clip.toJson() == before);
        for (size_t t = 0; t < clip.tracks.size(); ++t)
            for (size_t c = 0; c < clip.tracks[t].curves.size(); ++c) {
                const Curve& curve = clip.tracks[t].curves[c];
                if (curve.empty()) continue;
                ++curves;
                const ui::CurveView::Curve shown = clipCurve(clip.tracks[t], static_cast<int>(t), static_cast<int>(c));
                for (int i = 0; i <= 200; ++i) {
                    const float time = clip.length * static_cast<float>(i) / 200.0f;
                    if (shown.evaluate(time) != curve.evaluate(time)) ++different;
                }
            }
    }
    std::printf("  %zu clips, %zu curves\n", clips, curves);
    CHECK(clips >= 9 && curves > 50 && different == 0);
}

void testDragging() {
    ClipSource clip = oneCurve();
    Curve& c = clip.tracks[0].curves[0];
    View v{clip};
    v.frame(ImVec2(0, 0), false);
    // a key between two frames dragged up: its time stays, to the bit
    v.drag(v.at(1.01f, 40.0f), v.at(1.01f, 60.0f));
    CHECK(c.keys[1].time == 1.01f && std::fabs(c.keys[1].value - 60.0f) < 0.5f);
    CHECK((v.selection == std::vector{ui::CurveKeyRef{0, 0, 1}}));
    // and to the side: on a frame
    v.drag(v.at(c.keys[1].time, c.keys[1].value), v.at(1.52f, c.keys[1].value));
    CHECK(std::fabs(c.keys[1].time * 30.0f - std::round(c.keys[1].time * 30.0f)) < 1e-3f && std::fabs(c.keys[1].time - 1.52f) < 0.02f);

    // the handle after the key ends where its weight says; dragging it turns both sides, with Alt one
    c = oneCurve().tracks[0].curves[0];
    c.keys[1].tangent = TangentMode::Free;
    const float reach = (c.keys[2].time - c.keys[1].time) / 3.0f;
    c.keys[1].inTangent = c.keys[1].outTangent = 0.0f;
    v.selection = {{0, 0, 1}};
    v.view.fit();
    v.frame(ImVec2(0, 0), false);
    v.drag(v.at(1.01f + reach, 40.0f), v.at(1.01f + reach, 50.0f));
    CHECK(c.keys[1].tangent == TangentMode::Free && std::fabs(c.keys[1].outTangent - 10.0f / reach) < 1.0f && c.keys[1].inTangent == c.keys[1].outTangent);
    const float in = c.keys[1].inTangent;
    v.drag(v.at(1.01f + reach, 40.0f + c.keys[1].outTangent * reach), v.at(1.01f + reach, 30.0f), true);
    CHECK(c.keys[1].tangent == TangentMode::Broken && c.keys[1].inTangent == in && std::fabs(c.keys[1].outTangent + 10.0f / reach) < 1.0f);

    // no handles beside straight and held segments, nor outside the curve
    c.keys[0].interpolation = Interpolation::Linear;
    const ui::CurveView::Curve shown = clipCurve(clip.tracks[0], 0, 0);
    CHECK(!shown.key(0).handles && shown.key(1).handles && shown.key(1).inReach == 0.0f && shown.key(1).outReach > 0.0f);
    CHECK(shown.key(3).inReach > 0.0f && shown.key(3).outReach == 0.0f);

    // keys on every frame: the handles are shorter than the key is wide, and the key can still be dragged
    ClipSource dense = oneCurve();
    Curve& d = dense.tracks[0].curves[0];
    d.keys.clear();
    for (int i = 0; i <= 120; ++i) d.setKey(static_cast<float>(i) / 30.0f, static_cast<float>(i % 2) * 10.0f);
    View w{dense};
    w.selection = {{0, 0, 61}};
    w.frame(ImVec2(0, 0), false);
    const float time = d.keys[61].time;
    w.drag(w.at(time, 10.0f), w.at(time, 5.0f));
    CHECK(d.keys[61].time == time && std::fabs(d.keys[61].value - 5.0f) < 0.2f && d.keys[61].tangent == TangentMode::Clamped);

    // the blocking view: held until the next key
    const ui::CurveView::Curve held = clipCurve(clip.tracks[0], 0, 0, true);
    CHECK(held.evaluate(0.9f) == c.keys[0].value && held.evaluate(1.9f) == c.keys[1].value);
}

void testKeyEdits() {
    ClipSource clip = oneCurve();
    clip.tracks.push_back(clip.tracks[0]);
    clip.tracks[1].channel = BoneChannel::Position;
    clip.tracks[1].locked = true;
    const nlohmann::json before = clip.toJson();
    std::vector<ui::CurveKeyRef> gone = {{0, 0, 9}, {0, 7, 0}, {5, 0, 0}, {-1, -1, -1}, {0, 1, 0}};
    CHECK(!setInterpolation(clip, gone, Interpolation::Linear) && !setTangents(clip, gone, TangentMode::Free) && !deleteClipKeys(clip, gone));
    CHECK(!deleteClipKeys(clip, {{1, 0, 1}}) && clip.toJson() == before);  // locked
    gone.push_back({0, 0, 2});
    pruneClipKeys(clip, gone);
    CHECK((gone == std::vector{ui::CurveKeyRef{0, 0, 2}}));

    CHECK(setInterpolation(clip, {{0, 0, 0}, {0, 0, 2}, {1, 0, 0}}, Interpolation::Constant));
    const Curve& c = clip.tracks[0].curves[0];
    CHECK(c.keys[0].interpolation == Interpolation::Constant && c.keys[1].interpolation == Interpolation::Cubic &&
          c.keys[2].interpolation == Interpolation::Constant);
    CHECK(clip.tracks[1].curves[0].keys[0].interpolation == Interpolation::Cubic);
    CHECK(deleteClipKeys(clip, {{0, 0, 0}, {0, 0, 2}}));  // in any order: the right ones go
    CHECK(c.keys.size() == 2 && c.keys[0].time == 1.01f && c.keys[1].time == 4.0f);
}

}  // namespace

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 720);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    testClipsStayAsTheyAre();
    testDragging();
    testKeyEdits();
    ImGui::DestroyContext();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
