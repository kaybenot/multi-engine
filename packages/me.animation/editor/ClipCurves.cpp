#include "ClipCurves.h"

#include <algorithm>
#include <utility>

#include <imgui.h>

#include "me/editor/Colors.h"
#include "me/editor/I18n.h"

namespace me::editor {

using namespace me::anim;

namespace {

Curve& curveOfKey(ClipSource& clip, const ui::CurveKeyRef& k) { return clip.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)]; }

bool inClip(const ClipSource& clip, const ui::CurveKeyRef& k) {
    if (k.track < 0 || k.curve < 0 || k.key < 0 || static_cast<size_t>(k.track) >= clip.tracks.size()) return false;
    const SourceTrack& track = clip.tracks[static_cast<size_t>(k.track)];
    return static_cast<size_t>(k.curve) < track.curves.size() && static_cast<size_t>(k.key) < track.curves[static_cast<size_t>(k.curve)].keys.size();
}

// The keys that may change, the last ones first: taking one away leaves the places of the others.
std::vector<ui::CurveKeyRef> editable(const ClipSource& clip, std::vector<ui::CurveKeyRef> keys) {
    std::erase_if(keys, [&](const ui::CurveKeyRef& k) { return !inClip(clip, k) || clip.tracks[static_cast<size_t>(k.track)].locked; });
    std::stable_sort(keys.begin(), keys.end(), [](const ui::CurveKeyRef& a, const ui::CurveKeyRef& b) { return a.key > b.key; });
    return keys;
}

}  // namespace

ImU32 clipCurveColor(int curve, float alpha) {
    static const ui::Hue kHues[] = {ui::Hue::Red, ui::Hue::Green, ui::Hue::Blue, ui::Hue::Gray};
    return ui::hueColor(kHues[std::clamp(curve, 0, 3)], alpha);
}

ui::CurveView::Curve clipCurve(const SourceTrack& track, int trackIndex, int curveIndex, bool held) {
    const Curve& curve = track.curves[static_cast<size_t>(curveIndex)];
    ui::CurveView::Curve v;
    v.track = trackIndex;
    v.curve = curveIndex;
    v.color = clipCurveColor(curveIndex);
    v.locked = track.locked;
    v.keyCount = static_cast<int>(curve.keys.size());
    v.key = [&curve](int k) {
        const size_t i = static_cast<size_t>(k);
        const CurveKey& key = curve.keys[i];
        // a handle on every side where the segment is a curve, as long as its weight makes it
        const bool in = i > 0 && curve.keys[i - 1].interpolation == Interpolation::Cubic;
        const bool out = i + 1 < curve.keys.size() && key.interpolation == Interpolation::Cubic;
        ui::CurveView::Key shown{key.time, key.value, key.inTangent, key.outTangent, in || out};
        shown.inReach = in ? key.inWeight * (key.time - curve.keys[i - 1].time) : 0.0f;
        shown.outReach = out ? key.outWeight * (curve.keys[i + 1].time - key.time) : 0.0f;
        return shown;
    };
    if (held)
        v.evaluate = [&curve](float time) {
            const int k = curve.keyAt(time);
            return k >= 0 ? curve.keys[static_cast<size_t>(k)].value : curve.evaluate(time);
        };
    else v.evaluate = [&curve](float time) { return curve.evaluate(time); };
    return v;
}

ui::CurveView::Edit clipCurveEdit(ClipSource& clip, std::function<float(float)> snap) {
    ui::CurveView::Edit edit;
    edit.move = [&clip](const ui::CurveKeyRef& k, float time, float value) {
        Curve& c = curveOfKey(clip, k);
        CurveKey& key = c.keys[static_cast<size_t>(k.key)];
        key.time = time;
        key.value = value;
        c.updateTangents();
    };
    edit.turn = [&clip](const ui::CurveKeyRef& k, bool in, float slope) {
        CurveKey& key = curveOfKey(clip, k).keys[static_cast<size_t>(k.key)];
        if (ImGui::GetIO().KeyAlt) key.tangent = TangentMode::Broken;
        if (key.tangent != TangentMode::Broken) {
            key.tangent = TangentMode::Free;
            key.inTangent = key.outTangent = slope;
        } else {
            (in ? key.inTangent : key.outTangent) = slope;
        }
    };
    edit.snap = std::move(snap);
    return edit;
}

void pruneClipKeys(const ClipSource& clip, std::vector<ui::CurveKeyRef>& keys) {
    std::erase_if(keys, [&](const ui::CurveKeyRef& k) { return !inClip(clip, k); });
}

bool setInterpolation(ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys, Interpolation interpolation) {
    const std::vector<ui::CurveKeyRef> set = editable(clip, keys);
    for (const ui::CurveKeyRef& k : set) curveOfKey(clip, k).keys[static_cast<size_t>(k.key)].interpolation = interpolation;
    return !set.empty();
}

bool setTangents(ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys, TangentMode mode) {
    const std::vector<ui::CurveKeyRef> set = editable(clip, keys);
    for (const ui::CurveKeyRef& k : set) {
        Curve& c = curveOfKey(clip, k);
        c.keys[static_cast<size_t>(k.key)].tangent = mode;
        c.updateTangents();
    }
    return !set.empty();
}

bool deleteClipKeys(ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys) {
    const std::vector<ui::CurveKeyRef> set = editable(clip, keys);
    for (const ui::CurveKeyRef& k : set) {
        Curve& c = curveOfKey(clip, k);
        c.keys.erase(c.keys.begin() + k.key);
        c.updateTangents();
    }
    return !set.empty();
}

const char* clipCurveMenu(ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys) {
    const char* step = nullptr;
    if (ImGui::BeginMenu(tr("Interpolation"), !keys.empty())) {
        for (int i = 0; i < 3; ++i)
            if (ImGui::MenuItem(tr(interpolationName(static_cast<Interpolation>(i)))) && setInterpolation(clip, keys, static_cast<Interpolation>(i)))
                step = "Interpolation";
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Tangents"), !keys.empty())) {
        for (int i = 0; i < 4; ++i)
            if (ImGui::MenuItem(tr(tangentModeName(static_cast<TangentMode>(i)))) && setTangents(clip, keys, static_cast<TangentMode>(i))) step = "Tangents";
        ImGui::EndMenu();
    }
    return step;
}

}  // namespace me::editor
