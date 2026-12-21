// Drawing with masks on ImGui draw lists (me/ui/UiMaskDraw.h).
#include "me/ui/UiMaskDraw.h"

#include <algorithm>
#include <cmath>

#include "me/ui/UiMask.h"

namespace me::ui {

void beginMaskList(ImDrawList& list, const ImDrawList& like, const ImVec4& clip) {
    list._Data = like._Data;  // (another ImGui context since the list was last used: tests)
    list._ResetForNewFrame();
    list._SetPixelDensity(like._InvFringeScale);
    list.Flags = like.Flags;
    list.PushTexture(like._CmdHeader.TexRef);
    list.PushClipRect(ImVec2(clip.x, clip.y), ImVec2(std::max(clip.x, clip.z), std::max(clip.y, clip.w)), false);
}

void appendMasked(const ImDrawList& from, ImDrawList& to, std::span<const Vec2> outline) {
    MaskClipper clipper;
    clipper.setOutline(outline);
    MaskClipper::Pieces pieces;
    // a vertex inside a triangle: its UV and color from the corners' weights
    auto mix = [](const ImDrawVert* v[3], const float w[3], ImVec2& uv) {
        uv = ImVec2(v[0]->uv.x * w[0] + v[1]->uv.x * w[1] + v[2]->uv.x * w[2], v[0]->uv.y * w[0] + v[1]->uv.y * w[1] + v[2]->uv.y * w[2]);
        ImU32 col = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            const float c = static_cast<float>((v[0]->col >> shift) & 0xFF) * w[0] + static_cast<float>((v[1]->col >> shift) & 0xFF) * w[1] +
                            static_cast<float>((v[2]->col >> shift) & 0xFF) * w[2];
            col |= static_cast<ImU32>(std::clamp(static_cast<int>(std::lround(c)), 0, 255)) << shift;
        }
        return col;
    };
    for (const ImDrawCmd& cmd : from.CmdBuffer) {
        if (cmd.UserCallback || cmd.ElemCount < 3) continue;
        to.PushClipRect(ImVec2(cmd.ClipRect.x, cmd.ClipRect.y), ImVec2(cmd.ClipRect.z, cmd.ClipRect.w), false);
        to.PushTexture(cmd.TexRef);
        for (unsigned int e = 0; e + 2 < cmd.ElemCount; e += 3) {
            const ImDrawVert* v[3];
            for (int k = 0; k < 3; ++k) v[k] = &from.VtxBuffer[static_cast<int>(cmd.VtxOffset + from.IdxBuffer[static_cast<int>(cmd.IdxOffset + e) + k])];
            pieces.clear();
            switch (clipper.clip({v[0]->pos.x, v[0]->pos.y}, {v[1]->pos.x, v[1]->pos.y}, {v[2]->pos.x, v[2]->pos.y}, pieces)) {
                case MaskClipper::Result::Outside: break;
                case MaskClipper::Result::Inside: {
                    to.PrimReserve(3, 3);
                    const ImDrawIdx base = static_cast<ImDrawIdx>(to._VtxCurrentIdx);
                    for (int k = 0; k < 3; ++k) to.PrimWriteVtx(v[k]->pos, v[k]->uv, v[k]->col);
                    for (int k = 0; k < 3; ++k) to.PrimWriteIdx(static_cast<ImDrawIdx>(base + k));
                    break;
                }
                case MaskClipper::Result::Cut: {
                    size_t at = 0;
                    for (uint32_t count : pieces.counts) {
                        const int c = static_cast<int>(count);
                        to.PrimReserve((c - 2) * 3, c);
                        const ImDrawIdx base = static_cast<ImDrawIdx>(to._VtxCurrentIdx);
                        for (int k = 0; k < c; ++k) {
                            const MaskClipper::Corner& corner = pieces.corners[at + static_cast<size_t>(k)];
                            ImVec2 uv;
                            const ImU32 col = mix(v, corner.w, uv);
                            to.PrimWriteVtx(ImVec2(corner.pos.x, corner.pos.y), uv, col);
                        }
                        for (int k = 1; k + 1 < c; ++k) {
                            to.PrimWriteIdx(base);
                            to.PrimWriteIdx(static_cast<ImDrawIdx>(base + k));
                            to.PrimWriteIdx(static_cast<ImDrawIdx>(base + k + 1));
                        }
                        at += count;
                    }
                    break;
                }
            }
        }
        to.PopTexture();
        to.PopClipRect();
    }
}

}  // namespace me::ui
