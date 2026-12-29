#pragma once
// Drawing with masks (UiMask.h) on ImGui draw lists: a masked subtree is drawn into a list of its own, then its
// triangles, cut against the mask's outline, go into the real list with their clip rects and textures. Separate from
// UiRender.cpp so that the image tests (chart_tests) draw masks on the CPU.
#include <cstddef>
#include <span>

#include <imgui.h>

#include "me/ui/UiModel.h"

namespace me::ui {

// Draw lists of the UI's own (a masked subtree, a document in a render texture), kept between frames: one per index for the
// current ImGui context. They go away with it: an ImDrawList is registered in its context's shared data and must not outlive it.
ImDrawList& ownDrawList(size_t index);
// Empties `list` and sets it up like `like` (of the same ImGui context: pixel density, flags, texture) with `clip` (screen).
void beginMaskList(ImDrawList& list, const ImDrawList& like, const ImVec4& clip);
// The triangles of `from` inside `outline` (screen units, UiMask.h maskOutline), added to `to`: vertex colors and UVs
// interpolated where an edge is cut, each command's clip rect and texture kept.
void appendMasked(const ImDrawList& from, ImDrawList& to, std::span<const Vec2> outline);

}  // namespace me::ui
