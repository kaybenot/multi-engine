#pragma once
// The curves of a .clip in the shared curve view (ui::CurveView): what the Animation window and Animation Studio have in
// common. The windows choose which curves to show and own the selection; keys, tangents and handles work the same in both.
#include <functional>
#include <vector>

#include "me/animation/ClipSource.h"
#include "me/editor/CurveEditor.h"

namespace me::editor {

ImU32 clipCurveColor(int curve, float alpha = 1.0f);  // of x, y, z, w

// A track's curve for the view. It reads the track while the view draws: keep the clip as it is until then (values may change).
// `held`: every key held until the next one (blocking), instead of the curve as it plays.
ui::CurveView::Curve clipCurve(const anim::SourceTrack& track, int trackIndex, int curveIndex, bool held = false);

// Keys that move and handles that turn. A handle turns both sides of its key; Alt turns only its own from then on.
ui::CurveView::Edit clipCurveEdit(anim::ClipSource& clip, std::function<float(float)> snap);

// Drops the keys that the clip does not have (any more).
void pruneClipKeys(const anim::ClipSource& clip, std::vector<ui::CurveKeyRef>& keys);
// Sets the selected keys of tracks that are not locked. Returns whether there were any.
bool setInterpolation(anim::ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys, anim::Interpolation interpolation);
bool setTangents(anim::ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys, anim::TangentMode mode);
bool deleteClipKeys(anim::ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys);

// The Interpolation and Tangents submenus of a curve view's menu. The name of the undo step when one was picked, else null.
const char* clipCurveMenu(anim::ClipSource& clip, const std::vector<ui::CurveKeyRef>& keys);

}  // namespace me::editor
