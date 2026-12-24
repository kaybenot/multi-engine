#include "me/ui/UiRender.h"
#include "me/core/Profiler.h"

#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "me/render/AppWindow.h"
#include "me/render/Fonts.h"

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/ui/UiChartDraw.h"
#include "me/ui/UiLocalization.h"
#include "me/ui/UiMask.h"
#include "me/ui/UiMaskDraw.h"
#include "me/ui/UiSplitScreen.h"
#include "me/ui/UiTextDraw.h"
#include "me/core/Math.h"
#include "me/render/SceneRenderer.h"
#include "me/render/SurfaceUv.h"
#include "me/render/UiTexture.h"
#include "me/render/ViewOverlay.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/rendering/SkinnedPose.h"
#include "me/netcode/NetComponents.h"
#include "me/replication/ClientHost.h"
#include "me/ui/UiSystem.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"
#include "me/core/VirtualFiles.h"

#include "UiSurfaceMeshes.h"

namespace me::ui {

namespace {

ImU32 toU32(const Color& c, float opacity) {
    auto b = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return IM_COL32(b(c.r), b(c.g), b(c.b), b(c.a * opacity));
}

const char* nextChar(const char* p, const char* end) {
    if (p >= end) return end;
    ++p;
    while (p < end && (static_cast<unsigned char>(*p) & 0xC0) == 0x80) ++p;
    return p;
}

}  // namespace

// ============================================================================ resources

ImGuiResources& ImGuiResources::instance() {
    static ImGuiResources r;
    return r;
}

ImFont* ImGuiResources::font(AssetId id) {
    ImGuiIO& io = ImGui::GetIO();
    ImFont* fallback = render::defaultUiFont(*io.Fonts);  // not Fonts[0]: the editor's user can choose another one
    if (!id) return fallback;
    if (auto it = fonts_.find(id); it != fonts_.end()) return it->second;
    if (failedFonts_.count(id)) return fallback;
    AssetDatabase* db = activeAssets();
    const AssetInfo* info = db ? db->find(id) : nullptr;
    ImFont* f = nullptr;
    if (info) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        std::vector<uint8_t> bytes;  // loose, or in a game build's content package
        if (vfs::read(info->path, bytes) && !bytes.empty() && bytes.size() <= static_cast<size_t>(INT_MAX)) {
            void* data = IM_ALLOC(bytes.size());  // the atlas owns it (frees it with IM_FREE)
            std::memcpy(data, bytes.data(), bytes.size());
            f = io.Fonts->AddFontFromMemoryTTF(data, static_cast<int>(bytes.size()), 32.0f, &cfg);
        }
    }
    if (!f) {
        logWarn("UI: cannot load the font {}", info ? info->path.string() : AssetDatabase::idToString(id));
        failedFonts_[id] = true;
        return fallback;
    }
    fonts_[id] = f;
    return f;
}

Vec2 ImGuiResources::measureText(AssetId fontId, float size, std::string_view text, float wrapWidth) {
    ImFont* f = font(fontId);
    if (!f) return {size * 0.5f * static_cast<float>(text.size()), size};
    if (wrapWidth <= 0.0f) {
        const ImVec2 s = f->CalcTextSizeA(size, FLT_MAX, 0.0f, text.data(), text.data() + text.size());
        return {s.x, std::max(s.y, size)};
    }
    std::vector<std::string_view> lines;
    wrapLines(fontId, size, text, wrapWidth, lines);
    float w = 0.0f;
    for (std::string_view l : lines) w = std::max(w, f->CalcTextSizeA(size, FLT_MAX, 0.0f, l.data(), l.data() + l.size()).x);
    return {w, static_cast<float>(std::max<size_t>(1, lines.size())) * size};
}

void ImGuiResources::wrapLines(AssetId fontId, float size, std::string_view text, float wrapWidth, std::vector<std::string_view>& out) {
    out.clear();
    ImFont* f = font(fontId);
    const char* s = text.data();
    const char* end = s + text.size();
    for (;;) {
        const char* nl = static_cast<const char*>(std::memchr(s, '\n', static_cast<size_t>(end - s)));
        const char* lineEnd = nl ? nl : end;
        if (!f || wrapWidth <= 0.0f || lineEnd == s) {
            out.emplace_back(s, static_cast<size_t>(lineEnd - s));
        } else {
            const char* p = s;
            while (p < lineEnd) {
                const char* brk = f->CalcWordWrapPosition(size, p, lineEnd, wrapWidth);
                if (brk <= p) brk = nextChar(p, lineEnd);  // not even one character fits: one per line
                const char* e = brk;
                while (e > p && (e[-1] == ' ' || e[-1] == '\t')) --e;  // trailing blanks do not count
                out.emplace_back(p, static_cast<size_t>(e - p));
                p = brk;
                while (p < lineEnd && (*p == ' ' || *p == '\t')) ++p;
            }
        }
        if (!nl) break;
        s = nl + 1;
    }
}

float ImGuiResources::lineHeight(AssetId /*font*/, float size) { return size; }

float ImGuiResources::ascent(AssetId fontId, float size) {
    ImFont* f = font(fontId);
    const ImFontBaked* baked = f ? f->GetFontBaked(f->LegacySize) : nullptr;
    return baked && f->LegacySize > 0 ? baked->Ascent / f->LegacySize * size : size * 0.8f;
}

ImTextureID ImGuiResources::texture(AssetId id, Vec2* size) {
    if (!id || !renderer_) return ImTextureID{};
    uint32_t w = 0, h = 0;
    rhi::TextureView view = renderer_->textureView(id, &w, &h);
    if (!view) return ImTextureID{};
    if (size) *size = {static_cast<float>(w), static_cast<float>(h)};
    const uint64_t serial = renderer_->textureSerial(id);
    auto it = textures_.find(serial);
    if (it == textures_.end()) {
        // the image this one replaces (a render texture of another size, a file read again) goes
        std::erase_if(textures_, [&](const auto& t) {
            if (t.second.asset != id || t.second.renderer != renderer_) return false;
            me::render::uiRemoveTexture(t.second.texture);
            return true;
        });
        it = textures_.emplace(serial, Picture{id, renderer_, view.value, me::render::uiAddTexture(view)}).first;
    }
    return static_cast<ImTextureID>(it->second.texture);
}

uint64_t ImGuiResources::textureView(ImTextureID id) const {
    for (const auto& [serial, picture] : textures_)
        if (static_cast<ImTextureID>(picture.texture) == id) return picture.view;
    return renderer_ ? renderer_->uiLayerView(static_cast<uint64_t>(id)).value : 0;
}

bool ImGuiResources::imageSize(AssetId image, Vec2& out) { return texture(image, &out) != ImTextureID{}; }

// ============================================================================ drawing

namespace {

render::UiTextureDraw textureDraw(const ImDrawList& list, const ImGuiResources& res);

class Painter {
public:
    Painter(UiInstance& ui, const DrawParams& p) : ui_(ui), p_(p), res_(ImGuiResources::instance()) {}

    void run() {
        if (ui_.root() < 0) return;
        p_.draw->PushClipRect(ImVec2(p_.clip.x, p_.clip.y), ImVec2(p_.clip.z, p_.clip.w), true);
        node(ui_.root(), p_.opacity);
        popup();
        p_.draw->PopClipRect();
    }

private:
    ImVec2 pt(float x, float y) const { return ImVec2(p_.origin.x + x * p_.scale, p_.origin.y + y * p_.scale); }
    ImVec2 pmin(const Rect& r) const { return pt(r.x, r.y); }
    ImVec2 pmax(const Rect& r) const { return pt(r.right(), r.bottom()); }

    void box(const Rect& r, const ResolvedStyle& s, float opacity) {
        ImDrawList* d = p_.draw;
        const float radius = std::min(s.radius, std::min(r.w, r.h) * 0.5f) * p_.scale;
        if (s.shadowColor.a > 0.0f && s.shadowSize > 0.0f) {
            const float o = s.shadowSize * p_.scale;
            const ImVec2 off(s.shadowOffset.x * p_.scale, s.shadowOffset.y * p_.scale);
            for (int k = 4; k >= 1; --k) {  // a few growing layers: a soft edge without a blur pass
                const float grow = o * static_cast<float>(k) / 4.0f;
                Color c = s.shadowColor;
                c.a *= 0.22f * (1.0f - static_cast<float>(k - 1) / 4.0f);
                d->AddRectFilled(ImVec2(pmin(r).x - grow + off.x, pmin(r).y - grow + off.y), ImVec2(pmax(r).x + grow + off.x, pmax(r).y + grow + off.y),
                                 toU32(c, opacity), radius + grow);
            }
        }
        if (s.background.a > 0.0f) d->AddRectFilled(pmin(r), pmax(r), toU32(s.background, opacity), radius);
        if (s.borderWidth > 0.0f && s.borderColor.a > 0.0f) {
            const float t = s.borderWidth * p_.scale;
            d->AddRect(ImVec2(pmin(r).x + t * 0.5f, pmin(r).y + t * 0.5f), ImVec2(pmax(r).x - t * 0.5f, pmax(r).y - t * 0.5f),
                       toU32(s.borderColor, opacity), std::max(0.0f, radius - t * 0.5f), t);
        }
    }

    void image(const Rect& r, const ResolvedStyle& s, float opacity) {
        Vec2 px;
        ImTextureID tex = res_.texture(s.image, &px);
        if (tex == ImTextureID{} || px.x <= 0 || px.y <= 0) {
            if (s.image) p_.draw->AddRect(pmin(r), pmax(r), IM_COL32(255, 0, 255, static_cast<int>(120 * opacity)));  // missing texture
            return;
        }
        ImDrawList* d = p_.draw;
        const ImU32 tint = toU32(s.tint, opacity);
        const float radius = std::min(s.radius, std::min(r.w, r.h) * 0.5f) * p_.scale;
        switch (s.imageMode) {
            case ImageMode::Stretch: d->AddImageRounded(ImTextureRef(tex), pmin(r), pmax(r), ImVec2(0, 0), ImVec2(1, 1), tint, radius); break;
            case ImageMode::Fit: {
                const float k = std::min(r.w / px.x, r.h / px.y);
                const Rect f{r.x + (r.w - px.x * k) * 0.5f, r.y + (r.h - px.y * k) * 0.5f, px.x * k, px.y * k};
                d->AddImageRounded(ImTextureRef(tex), pmin(f), pmax(f), ImVec2(0, 0), ImVec2(1, 1), tint, radius);
                break;
            }
            case ImageMode::Fill: {
                const float k = std::max(r.w / px.x, r.h / px.y);
                const float uw = r.w / (px.x * k), vh = r.h / (px.y * k);
                d->AddImageRounded(ImTextureRef(tex), pmin(r), pmax(r), ImVec2((1 - uw) * 0.5f, (1 - vh) * 0.5f), ImVec2((1 + uw) * 0.5f, (1 + vh) * 0.5f),
                                   tint, radius);
                break;
            }
            case ImageMode::Sliced: {
                // borders keep their pixel size (in document units), the middle stretches
                Edges e = s.slice;
                const float sx = std::min(1.0f, r.w / std::max(1.0f, e.left + e.right));
                const float sy = std::min(1.0f, r.h / std::max(1.0f, e.top + e.bottom));
                const float xs[4] = {r.x, r.x + e.left * sx, r.right() - e.right * sx, r.right()};
                const float ys[4] = {r.y, r.y + e.top * sy, r.bottom() - e.bottom * sy, r.bottom()};
                const float us[4] = {0, e.left / px.x, 1 - e.right / px.x, 1};
                const float vs[4] = {0, e.top / px.y, 1 - e.bottom / px.y, 1};
                for (int y = 0; y < 3; ++y)
                    for (int x = 0; x < 3; ++x) {
                        if (xs[x + 1] <= xs[x] || ys[y + 1] <= ys[y]) continue;
                        d->AddImage(ImTextureRef(tex), pt(xs[x], ys[y]), pt(xs[x + 1], ys[y + 1]), ImVec2(us[x], vs[y]), ImVec2(us[x + 1], vs[y + 1]), tint);
                    }
                break;
            }
        }
    }

    // Text inside `r` (document units), aligned; `color` overrides the style's.
    void text(const Rect& r, const ResolvedStyle& s, std::string_view t, float opacity, const Color* color = nullptr, float scrollX = 0.0f) {
        if (t.empty()) return;
        ImFont* f = res_.font(s.font);
        if (!f) return;
        lines_.clear();
        res_.wrapLines(s.font, s.fontSize, t, s.wrap ? r.w : 0.0f, lines_);
        const float lineH = s.fontSize * s.lineSpacing;
        const float total = lineH * static_cast<float>(lines_.size());
        float y = r.y;
        if (s.verticalAlign == VerticalAlign::Middle) y += (r.h - total) * 0.5f;
        else if (s.verticalAlign == VerticalAlign::Bottom) y += r.h - total;
        const ImU32 col = toU32(color ? *color : s.color, opacity);
        const ImVec4 clip(std::max(pmin(r).x, p_.clip.x), std::max(pmin(r).y - lineH * p_.scale, p_.clip.y), std::min(pmax(r).x, p_.clip.z),
                          std::min(pmax(r).y + lineH * p_.scale, p_.clip.w));
        for (std::string_view line : lines_) {
            float x = r.x - scrollX;
            if (s.textAlign != TextAlign::Left) {
                const float w = f->CalcTextSizeA(s.fontSize, FLT_MAX, 0.0f, line.data(), line.data() + line.size()).x;
                x += s.textAlign == TextAlign::Center ? (r.w - w) * 0.5f : r.w - w;
            }
            const ImVec2 at = pt(x, y + (lineH - s.fontSize) * 0.5f);
            p_.draw->AddText(f, s.fontSize * p_.scale, ImVec2(std::round(at.x), std::round(at.y)), col, line.data(), line.data() + line.size(), 0.0f, &clip);
            y += lineH;
        }
    }

    // A Text / Button / Toggle label with tags (UiRichText.h), laid out by the document like its size was.
    void richLabel(int i, const ResolvedStyle& s, float opacity) {
        Vec2 origin;
        const TextLayout& layout = ui_.labelLayout(i, origin);
        TextDrawStyle st;
        st.origin = pt(origin.x, origin.y);
        st.scale = p_.scale;
        st.color = toU32(s.color, 1.0f);
        st.opacity = opacity;
        Color link;
        st.linkColor = toU32(ui_.token("link", link) ? link : Color{0.29f, 0.56f, 0.89f, 1.0f}, 1.0f);
        st.hoveredLink = ui_.hoveredLinkNode() == i ? ui_.hoveredLink() : -1;
        st.clip = p_.clip;
        st.font = [this](AssetId id) { return res_.font(id); };
        st.texture = [this](AssetId id) { return res_.texture(id); };
        drawTextLayout(p_.draw, layout, st);
    }

    Rect content(const UiInstance::Node& n) const {
        const Edges& p = n.desc.layout.padding;
        return {n.rect.x + p.left, n.rect.y + p.top, std::max(0.0f, n.rect.w - p.horizontal()), std::max(0.0f, n.rect.h - p.vertical())};
    }

    void node(int i, float opacity) {
        const UiInstance::Node& n = ui_.node(i);
        if (!n.alive || !n.visible) return;
        const ResolvedStyle& s = n.look;
        if (opacity * s.opacity <= 0.003f) return;
        if (s.translate == Vec2{} && s.scale == Vec2{1.0f, 1.0f}) {
            body(i, n, s, opacity * s.opacity);
            return;
        }
        if (std::fabs(s.scale.x) < 1e-3f || std::fabs(s.scale.y) < 1e-3f) return;
        // translate / scale (animations): drawn as laid out, then its vertices and clip rects moved. Meanwhile the clip
        // is the outer one moved back, so that after the move it is where it was.
        const ImVec2 pivot = pt(n.rect.center().x, n.rect.center().y);
        const ImVec2 sc(s.scale.x, s.scale.y), off(s.translate.x * p_.scale, s.translate.y * p_.scale);
        auto forward = [&](ImVec2 v) { return ImVec2(pivot.x + (v.x - pivot.x) * sc.x + off.x, pivot.y + (v.y - pivot.y) * sc.y + off.y); };
        auto back = [&](ImVec2 v) { return ImVec2(pivot.x + (v.x - off.x - pivot.x) / sc.x, pivot.y + (v.y - off.y - pivot.y) / sc.y); };
        const ImVec4 outer = p_.clip;
        const ImVec2 c0 = back(ImVec2(outer.x, outer.y)), c1 = back(ImVec2(outer.z, outer.w));
        p_.clip = ImVec4(std::min(c0.x, c1.x), std::min(c0.y, c1.y), std::max(c0.x, c1.x), std::max(c0.y, c1.y));
        ImDrawList* d = p_.draw;
        d->PushClipRect(ImVec2(p_.clip.x, p_.clip.y), ImVec2(p_.clip.z, p_.clip.w), false);
        const int firstCmd = d->CmdBuffer.Size - 1;
        const int firstVtx = d->VtxBuffer.Size;
        body(i, n, s, opacity * s.opacity);
        for (int v = firstVtx; v < d->VtxBuffer.Size; ++v) d->VtxBuffer[v].pos = forward(d->VtxBuffer[v].pos);
        for (int c = std::max(0, firstCmd); c < d->CmdBuffer.Size; ++c) {
            ImVec4& clip = d->CmdBuffer[c].ClipRect;
            const ImVec2 a = forward(ImVec2(clip.x, clip.y)), b = forward(ImVec2(clip.z, clip.w));
            clip = ImVec4(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
        }
        d->PopClipRect();
        p_.clip = outer;
    }

    void body(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        if (n.desc.mask.shape == MaskShape::None) {
            content(i, n, s, opacity);
            return;
        }
        // a mask (UiMask.h): the element and its children drawn into a list of their own, then their triangles cut against
        // the shape into the real one (where outer transforms move them like any other vertices)
        if (n.desc.mask.soft() && softMask(i, n, s, opacity)) return;
        const Rect screen{pmin(n.rect).x, pmin(n.rect).y, n.rect.w * p_.scale, n.rect.h * p_.scale};
        std::vector<Vec2> outline;
        maskOutline(n.desc.mask, screen, s.radius * p_.scale, 1.0f, outline);
        if (outline.empty()) {  // a polygon without 3 points: drawn as if it had no mask
            content(i, n, s, opacity);
            return;
        }
        ImDrawList* real = p_.draw;
        ImDrawList* own = maskList(real);
        p_.draw = own;
        content(i, n, s, opacity);
        p_.draw = real;
        --maskDepth_;
        appendMasked(*own, *real, outline);
    }

    // A soft-edged or image mask: the element and its children go to the renderer as a layer (me/render/UiTexture.h), a
    // picture of its pixels on the screen with the mask in its alpha, and one quad shows it. False: not possible here (no
    // renderer, too big), the caller cuts at the outline instead.
    bool softMask(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        render::SceneRenderer* renderer = res_.renderer();
        if (!renderer) return false;
        const MaskDesc& mask = n.desc.mask;
        const Rect screen{pmin(n.rect).x, pmin(n.rect).y, n.rect.w * p_.scale, n.rect.h * p_.scale};
        std::vector<Vec2> outline;
        maskOutline(mask, screen, s.radius * p_.scale, 1.0f, outline);
        if (outline.empty()) return false;
        render::UiLayerDraw layer;
        if (mask.shape == MaskShape::Image) {
            uint32_t w = 0, h = 0;
            if (!renderer->textureView(mask.image, &w, &h)) {
                if (renderer->loadingAssets() == 0) content(i, n, s, opacity);  // no such picture: without a mask
                return true;                                                    // (still being read: nothing yet)
            }
            const Rect uv = maskImageUv(mask.imageMode, {screen.w, screen.h}, {static_cast<float>(w), static_cast<float>(h)});
            layer.mask.imageUv[0] = uv.x;
            layer.mask.imageUv[1] = uv.y;
            layer.mask.imageUv[2] = uv.right();
            layer.mask.imageUv[3] = uv.bottom();
        }
        // its pixels: the shape's box, as far as something of it can be seen
        const float px = p_.pixels > 0.0f ? p_.pixels : std::max(ImGui::GetIO().DisplayFramebufferScale.x, 0.01f);
        Vec2 lo = outline[0], hi = outline[0];
        for (const Vec2& v : outline) {
            lo = {std::min(lo.x, v.x), std::min(lo.y, v.y)};
            hi = {std::max(hi.x, v.x), std::max(hi.y, v.y)};
        }
        const float x0 = std::floor(std::max(lo.x, p_.clip.x) * px), y0 = std::floor(std::max(lo.y, p_.clip.y) * px);
        const float x1 = std::ceil(std::min(hi.x, p_.clip.z) * px), y1 = std::ceil(std::min(hi.y, p_.clip.w) * px);
        if (x1 <= x0 || y1 <= y0) return true;
        constexpr float kLargestLayer = 8000.0f;  // what every GPU's textures can hold
        if (x1 - x0 > kLargestLayer || y1 - y0 > kLargestLayer) return false;
        const ImVec4 outer = p_.clip;
        p_.clip = ImVec4(x0 / px, y0 / px, x1 / px, y1 / px);
        ImDrawList* real = p_.draw;
        ImDrawList* own = maskList(real);
        p_.draw = own;
        content(i, n, s, opacity);
        p_.draw = real;
        --maskDepth_;
        const ImVec4 box = p_.clip;
        p_.clip = outer;
        layer.content = textureDraw(*own, res_);
        if (layer.content.commands.empty()) return true;  // nothing in it
        for (render::UiVertex& v : layer.content.vertices) {
            v.x = v.x * px - x0;
            v.y = v.y * px - y0;
        }
        for (render::UiDrawCommand& c : layer.content.commands)
            for (int k = 0; k < 4; ++k) c.clip[k] = c.clip[k] * px - (k % 2 ? y0 : x0);
        layer.width = static_cast<uint32_t>(x1 - x0);
        layer.height = static_cast<uint32_t>(y1 - y0);
        render::UiMask& m = layer.mask;
        m.kind = mask.shape == MaskShape::Image     ? render::UiMaskKind::Image
                 : mask.shape == MaskShape::Polygon ? render::UiMaskKind::Polygon
                 : mask.shape == MaskShape::Ellipse ? render::UiMaskKind::Ellipse
                                                    : render::UiMaskKind::Rounded;
        m.rect[0] = screen.x * px - x0;
        m.rect[1] = screen.y * px - y0;
        m.rect[2] = screen.w * px;
        m.rect[3] = screen.h * px;
        m.radius = s.radius * p_.scale * px;
        m.feather = mask.feather * p_.scale * px;
        if (mask.shape == MaskShape::Polygon)
            for (const Vec2& v : outline) m.points.push_back({v.x * px - x0, v.y * px - y0});
        m.image = mask.image;
        m.luminance = mask.luminance;
        m.invert = mask.invert;
        render::UiLayer placed;
        if (!renderer->queueUiLayer(std::move(layer), static_cast<uint64_t>(ImGui::GetFrameCount()), placed)) return false;
        real->AddImage(ImTextureRef(static_cast<ImTextureID>(placed.texture)), ImVec2(box.x, box.y), ImVec2(box.z, box.w), ImVec2(placed.uv[0], placed.uv[1]),
                       ImVec2(placed.uv[2], placed.uv[3]));
        return true;
    }

    // A draw list for a masked subtree, set up like the real one (one per nesting depth, kept between frames).
    ImDrawList* maskList(ImDrawList* like) {
        static std::vector<std::unique_ptr<ImDrawList>> pool;
        if (static_cast<size_t>(maskDepth_) >= pool.size()) pool.push_back(std::make_unique<ImDrawList>(like->_Data));
        ImDrawList* d = pool[static_cast<size_t>(maskDepth_++)].get();
        beginMaskList(*d, *like, p_.clip);
        return d;
    }

    void content(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        const Rect& r = n.rect;
        // nothing of it is on screen: skip the subtree (long lists)
        if (pmax(r).x < p_.clip.x || pmax(r).y < p_.clip.y || pmin(r).x > p_.clip.z || pmin(r).y > p_.clip.w) {
            if (!hasOverflowingChildren(n)) return;
        }
        switch (n.desc.type) {
            case ElementType::Toggle: toggle(i, n, s, opacity); break;
            case ElementType::Slider: slider(i, n, s, opacity); break;
            case ElementType::ProgressBar: progress(i, n, s, opacity); break;
            case ElementType::InputField: input(i, n, s, opacity); break;
            case ElementType::Dropdown: dropdown(i, n, s, opacity); break;
            case ElementType::Chart: chart(i, n, s, opacity); break;
            case ElementType::Joystick: joystick(i, n, s, opacity); break;
            default:
                box(r, s, opacity);
                if (s.image && n.desc.type != ElementType::ScrollView && n.desc.type != ElementType::ListView) image(content(n), s, opacity);
                if (ui_.isRichText(i)) richLabel(i, s, opacity);
                else if (n.desc.type == ElementType::Text || n.desc.type == ElementType::Button) text(content(n), s, n.text, opacity);
                break;
        }
        const bool clips = n.desc.layout.clip || n.desc.type == ElementType::ScrollView || n.desc.type == ElementType::ListView;
        if (clips) pushClip(r);
        for (int c : n.children) node(c, opacity);
        if (clips) popClip();
        Rect track, thumb;
        if (ui_.scrollbar(i, track, thumb))
            p_.draw->AddRectFilled(pmin(thumb), pmax(thumb), toU32(s.handleColor, opacity), thumb.w * 0.5f * p_.scale);
    }

    bool hasOverflowingChildren(const UiInstance::Node& n) const {
        return !n.children.empty() && !(n.desc.layout.clip || n.desc.type == ElementType::ScrollView || n.desc.type == ElementType::ListView);
    }

    void pushClip(const Rect& r) {
        const ImVec4 old = p_.clip;
        clips_.push_back(old);
        p_.clip = ImVec4(std::max(old.x, pmin(r).x), std::max(old.y, pmin(r).y), std::min(old.z, pmax(r).x), std::min(old.w, pmax(r).y));
        p_.draw->PushClipRect(ImVec2(p_.clip.x, p_.clip.y), ImVec2(std::max(p_.clip.x, p_.clip.z), std::max(p_.clip.y, p_.clip.w)), true);
    }
    void popClip() {
        p_.draw->PopClipRect();
        p_.clip = clips_.back();
        clips_.pop_back();
    }

    // The chart's colors: the element's style (background, grid = borderColor, labels = color, the first
    // series = fillColor) and the document's tokens chart1..chart6, chartGood / chartWarn / chartBad.
    void chart(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        if (!n.chart) return;
        ChartStyle cs;
        cs.font = res_.font(s.font);
        cs.fontSize = s.fontSize * p_.scale;
        cs.scale = p_.scale;
        cs.background = toU32(s.background, opacity);
        cs.radius = s.radius * p_.scale;
        cs.grid = toU32(s.borderColor, opacity);
        cs.text = toU32(s.color, opacity);
        cs.palette[0] = toU32(s.fillColor, 1.0f);
        Color c;
        static const char* kPalette[] = {"chart1", "chart2", "chart3", "chart4", "chart5", "chart6"};
        for (int k = 0; k < 6; ++k)
            if (ui_.token(kPalette[k], c)) cs.palette[k] = toU32(c, 1.0f);
        if (ui_.token("chartGood", c)) cs.good = toU32(c, 1.0f);
        if (ui_.token("chartWarn", c)) cs.warn = toU32(c, 1.0f);
        if (ui_.token("chartBad", c)) cs.bad = toU32(c, 1.0f);
        const ChartDesc& d = n.desc.chart;
        for (size_t k = 0; k < d.series.size() && k < 8; ++k) cs.seriesColors[k] = colorOf(d.series[k].color);
        for (size_t k = 0; k < d.thresholds.size() && k < 8; ++k) cs.thresholdColors[k] = colorOf(d.thresholds[k].color);
        cs.opacity = opacity;
        const Rect r = content(n);
        if (s.background.a > 0.0f) p_.draw->AddRectFilled(pmin(n.rect), pmax(n.rect), cs.background, cs.radius);
        cs.background = 0;
        ImVec2 mouse = ImGui::GetIO().MousePos;
        Vec2 pointer;
        const bool over = ui_.pointer(pointer) && ui_.pointerNode() == i;
        if (over) {  // the document's own pointer: it may be drawn into a texture, away from the mouse
            pointer = ui_.toLocal(i, pointer);
            mouse = pt(pointer.x, pointer.y);
        }
        drawChart(p_.draw, pmin(r), pmax(r), d, *n.chart, cs, over || p_.hoverCharts ? &mouse : nullptr);
    }

    // a series' / threshold's own color (0: from the palette)
    ImU32 colorOf(const ColorValue& v) const {
        Color c;
        if (!v.token.empty()) return ui_.token(v.token, c) ? toU32(c, 1.0f) : 0u;
        return v.color.a > 0.0f ? toU32(v.color, 1.0f) : 0u;
    }

    void toggle(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        const Rect c = content(n);
        const float b = s.fontSize * 1.1f;
        const Rect boxRect{c.x, c.y + (c.h - b) * 0.5f, b, b};
        box(boxRect, s, opacity);
        if (n.checked) {
            const float inset = b * 0.18f;
            const Rect fill{boxRect.x + inset, boxRect.y + inset, b - 2 * inset, b - 2 * inset};
            p_.draw->AddRectFilled(pmin(fill), pmax(fill), toU32(s.fillColor, opacity), std::max(0.0f, s.radius - inset * 0.5f) * p_.scale);
            const ImVec2 pts[3] = {pt(fill.x + fill.w * 0.18f, fill.y + fill.h * 0.52f), pt(fill.x + fill.w * 0.42f, fill.y + fill.h * 0.76f),
                                   pt(fill.x + fill.w * 0.84f, fill.y + fill.h * 0.26f)};
            p_.draw->AddPolyline(pts, 3, toU32(s.color, opacity), std::max(1.5f, b * 0.12f * p_.scale));
        }
        if (ui_.isRichText(i)) {
            richLabel(i, s, opacity);
            return;
        }
        ResolvedStyle label = s;
        label.textAlign = TextAlign::Left;
        label.wrap = false;
        const float gap = s.fontSize * 0.4f;
        text({c.x + b + gap, c.y, std::max(0.0f, c.w - b - gap), c.h}, label, n.text, opacity);
    }

    void slider(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        const Rect& r = n.rect;
        const float handle = r.h * 0.5f;
        const float trackH = std::max(2.0f, r.h * 0.28f);
        const Rect track{r.x + handle, r.y + (r.h - trackH) * 0.5f, std::max(0.0f, r.w - 2 * handle), trackH};
        const float rad = std::min(s.radius, trackH * 0.5f) * p_.scale;
        p_.draw->AddRectFilled(pmin(track), pmax(track), toU32(s.background, opacity), rad);
        const float t = ui_.normalizedValue(i);
        const Rect fill{track.x, track.y, track.w * t, track.h};
        if (fill.w > 0.0f) p_.draw->AddRectFilled(pmin(fill), pmax(fill), toU32(s.fillColor, opacity), rad);
        const ImVec2 center = pt(track.x + track.w * t, r.y + r.h * 0.5f);
        p_.draw->AddCircleFilled(center, handle * 0.8f * p_.scale, toU32(s.handleColor, opacity), 24);
        if (s.borderWidth > 0.0f && s.borderColor.a > 0.0f)
            p_.draw->AddCircle(center, (handle * 0.8f + s.borderWidth) * p_.scale, toU32(s.borderColor, opacity), 24, s.borderWidth * p_.scale);
    }

    void joystick(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        const Vec2 c = ui_.joystickCenter(i);
        const float radius = ui_.joystickRadius(i), r = radius * p_.scale;
        const ImVec2 center = pt(c.x, c.y);
        if (s.background.a > 0.0f) p_.draw->AddCircleFilled(center, r, toU32(s.background, opacity), 48);
        if (s.image) image({c.x - radius, c.y - radius, 2 * radius, 2 * radius}, s, opacity);
        if (s.borderWidth > 0.0f && s.borderColor.a > 0.0f) p_.draw->AddCircle(center, r, toU32(s.borderColor, opacity), 48, s.borderWidth * p_.scale);
        p_.draw->AddCircleFilled(pt(c.x + n.stickHandle.x, c.y + n.stickHandle.y), r * n.desc.joystick.handleSize, toU32(s.handleColor, opacity), 32);
    }

    void progress(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        const Rect& r = n.rect;
        ResolvedStyle back = s;
        box(r, back, opacity);
        const float t = ui_.normalizedValue(i);
        if (t > 0.0f) {
            const Rect fill{r.x, r.y, r.w * t, r.h};
            const float radius = std::min(s.radius, std::min(fill.w, fill.h) * 0.5f) * p_.scale;
            p_.draw->AddRectFilled(pmin(fill), pmax(fill), toU32(s.fillColor, opacity), radius);
        }
        text(content(n), s, n.text, opacity);
    }

    void input(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        box(n.rect, s, opacity);
        const Rect c = content(n);
        const bool focused = ui_.focused() == i;
        const bool multi = n.desc.multiline && !n.desc.password;
        pushClip(c);
        if (n.text.empty()) {
            if (!n.desc.placeholder.empty()) {
                ResolvedStyle st = s;
                st.wrap = multi;
                if (multi) st.verticalAlign = VerticalAlign::Top;
                Color ph = s.color;
                ph.a *= 0.45f;
                text(c, st, localize(n.desc.placeholder), opacity, &ph);
            }
        }
        Vec2 origin;
        const TextLayout& layout = ui_.fieldLayout(i, origin);
        if (focused && n.anchor != n.caret) {  // the selection, under the text (line by line; a selected line break shows as a little more)
            const uint32_t lo = ui_.shownOffset(i, std::min(n.anchor, n.caret)), hi = ui_.shownOffset(i, std::max(n.anchor, n.caret));
            const Color selection = Color::rgba(0x4a, 0x90, 0xe2, 102);  // #4a90e2, alpha 0.4
            for (size_t k = 0; k < layout.lines.size(); ++k) {
                const TextLine& line = layout.lines[k];
                const bool last = k + 1 == layout.lines.size();
                const uint32_t a = std::max(lo, line.begin), b = std::min(hi, line.end);
                const bool pastEnd = !last && hi > line.end;
                if (a > b || (a == b && !pastEnd)) continue;
                const float x0 = layout.caretX(a, res_);
                float x1 = layout.caretX(b, res_);
                if (pastEnd) x1 += s.fontSize * 0.3f;
                p_.draw->AddRectFilled(pt(origin.x + x0, origin.y + line.y), pt(origin.x + x1, origin.y + line.y + line.height), toU32(selection, opacity));
            }
        }
        if (!n.text.empty()) {
            TextDrawStyle st;
            st.origin = pt(origin.x, origin.y);
            st.scale = p_.scale;
            st.color = toU32(s.color, 1.0f);
            st.opacity = opacity;
            st.clip = p_.clip;
            st.font = [this](AssetId id) { return res_.font(id); };
            drawTextLayout(p_.draw, layout, st);
        }
        if (focused && std::fmod(ui_.caretTime(), 1.0f) < 0.55f && !layout.lines.empty()) {
            const uint32_t at = ui_.shownOffset(i, n.caret);
            const TextLine& line = layout.lines[static_cast<size_t>(layout.lineOf(at))];
            const float x = origin.x + layout.caretX(at, res_);
            const float h = std::min(line.height, s.fontSize * 1.15f);
            const float y = origin.y + line.y + (line.height - h) * 0.5f;
            p_.draw->AddLine(pt(x, y), pt(x, y + h), toU32(s.color, opacity), std::max(1.0f, p_.scale * 1.5f));
        }
        popClip();
    }

    void dropdown(int i, const UiInstance::Node& n, const ResolvedStyle& s, float opacity) {
        box(n.rect, s, opacity);
        const Rect c = content(n);
        const float arrow = s.fontSize * 0.45f;
        text({c.x, c.y, std::max(0.0f, c.w - s.fontSize), c.h}, s, ui_.displayText(i), opacity);
        const float cx = c.right() - s.fontSize * 0.5f, cy = c.y + c.h * 0.5f;
        const bool open = ui_.openDropdown() == i;
        const float dir = open ? -1.0f : 1.0f;
        p_.draw->AddTriangleFilled(pt(cx - arrow * 0.6f, cy - arrow * 0.3f * dir), pt(cx + arrow * 0.6f, cy - arrow * 0.3f * dir),
                                   pt(cx, cy + arrow * 0.4f * dir), toU32(s.color, opacity));
    }

    // The open dropdown's options, over everything else.
    void popup() {
        const int i = ui_.openDropdown();
        if (i < 0 || !ui_.isShown(i)) return;
        const UiInstance::Node& n = ui_.node(i);
        const ResolvedStyle& s = n.look;
        const Rect r = ui_.dropdownRect();
        ResolvedStyle panel = s;
        Color bg = s.background;
        bg.a = std::max(bg.a, 0.97f);
        panel.background = bg;
        panel.borderColor = s.fillColor;
        panel.borderWidth = 1.0f;
        panel.shadowColor = {0, 0, 0, 0.6f};
        panel.shadowSize = 10.0f;
        panel.shadowOffset = {0, 4};
        box(r, panel, 1.0f);
        const float itemH = ui_.dropdownItemHeight();
        for (size_t k = 0; k < n.desc.options.size(); ++k) {
            const Rect row{r.x, r.y + itemH * static_cast<float>(k), r.w, itemH};
            if (static_cast<int>(k) == ui_.dropdownHover()) {
                Color h = s.fillColor;
                h.a *= 0.45f;
                p_.draw->AddRectFilled(pmin(row), pmax(row), toU32(h, 1.0f), 3.0f * p_.scale);
            }
            ResolvedStyle st = s;
            st.textAlign = TextAlign::Left;
            st.wrap = false;
            const Edges& pad = n.desc.layout.padding;
            text({row.x + pad.left, row.y, std::max(0.0f, row.w - pad.horizontal()), row.h}, st, localize(n.desc.options[k]), 1.0f);
        }
    }

    UiInstance& ui_;
    DrawParams p_;
    ImGuiResources& res_;
    std::vector<std::string_view> lines_;
    std::vector<ImVec4> clips_;
    int maskDepth_ = 0;  // masked subtrees being drawn (each into a list of its own)
};

}  // namespace

void drawInstance(UiInstance& ui, const DrawParams& params) {
    if (!params.draw || !ui.loaded() || ui.root() < 0) return;
    ME_PROFILE_SCOPE("UI: draw document");
    ui.layout();
    Painter(ui, params).run();
}

// ============================================================================ documents in render textures

// ============================================================================ meshes

namespace {
std::shared_ptr<const UiSurfaceMesh> surfaceMesh(const MeshData& mesh, const std::vector<uint32_t>& parts) {
    auto out = std::make_shared<UiSurfaceMesh>();
    if (parts.empty()) addSurfaceTriangles(*out, mesh);
    for (uint32_t i : parts)
        if (i < mesh.submeshes.size() && mesh.submeshes[i].indexCount) addSurfaceTriangles(*out, mesh, mesh.submeshes[i].firstIndex, mesh.submeshes[i].indexCount);
    return out;
}
}  // namespace

SurfaceMeshes& SurfaceMeshes::instance() {
    static SurfaceMeshes meshes;
    return meshes;
}

std::shared_ptr<const UiSurfaceMesh> SurfaceMeshes::get(uint64_t asset, const std::vector<uint32_t>& parts, bool now) {
    const auto [it, added] = entries_.try_emplace({asset, parts});
    Entry& entry = it->second;
    entry.used = clock_;
    if (added) {
        MeshData mesh;  // built-in and generated ones (cloth)
        entry.generated = builtinMesh(asset, mesh);
        if (entry.generated) entry.mesh = surfaceMesh(mesh, parts);
    }
    if (entry.generated) return entry.mesh;
    registerRenderingAssetLoaders();
    entry.file = now ? AssetManager::instance().loadNow<MeshData>(asset) : AssetManager::instance().load<MeshData>(asset);
    if (const std::shared_ptr<const MeshData> mesh = entry.file.get(); mesh && (!entry.mesh || entry.version != entry.file.version())) {
        entry.version = entry.file.version();
        entry.mesh = surfaceMesh(*mesh, parts);
    }
    return entry.mesh;
}

void SurfaceMeshes::trim() {
    constexpr uint64_t kKept = 600;  // (about ten seconds)
    ++clock_;
    std::erase_if(entries_, [&](const auto& e) { return e.second.used + kKept < clock_; });
}

namespace {

// ImGui's own textures (the font atlas) as the renderer's CPU images: uploaded again when ImGui baked glyphs into them.
struct AtlasState {
    int width = 0, height = 0;
    ImTextureRect used{};
};
std::unordered_map<uint64_t, AtlasState>& atlasStates() {
    static std::unordered_map<uint64_t, AtlasState> states;
    return states;
}

// The triangles of `list` (drawn at the texture's pixels) as a renderer draw: 32-bit indices, each command's clip and
// texture (a texture asset's view, or the font atlas's pixels).
render::UiTextureDraw textureDraw(const ImDrawList& list, const ImGuiResources& res) {
    static_assert(sizeof(ImDrawVert) == sizeof(render::UiVertex) && offsetof(ImDrawVert, uv) == offsetof(render::UiVertex, u) &&
                  offsetof(ImDrawVert, col) == offsetof(render::UiVertex, color));
    render::UiTextureDraw out;
    out.vertices.resize(static_cast<size_t>(list.VtxBuffer.Size));
    if (!out.vertices.empty()) std::memcpy(static_cast<void*>(out.vertices.data()), list.VtxBuffer.Data, out.vertices.size() * sizeof(ImDrawVert));
    for (const ImDrawCmd& cmd : list.CmdBuffer) {
        if (cmd.UserCallback || cmd.ElemCount == 0) continue;
        if (cmd.ClipRect.z <= cmd.ClipRect.x || cmd.ClipRect.w <= cmd.ClipRect.y) continue;
        render::UiDrawCommand c;
        c.firstIndex = static_cast<uint32_t>(out.indices.size());
        c.indexCount = cmd.ElemCount;
        c.clip[0] = cmd.ClipRect.x;
        c.clip[1] = cmd.ClipRect.y;
        c.clip[2] = cmd.ClipRect.z;
        c.clip[3] = cmd.ClipRect.w;
        for (unsigned int i = 0; i < cmd.ElemCount; ++i) out.indices.push_back(cmd.VtxOffset + list.IdxBuffer[static_cast<int>(cmd.IdxOffset + i)]);
        if (ImTextureData* t = cmd.TexRef._TexData) {
            if (t->Pixels && t->Width > 0 && t->Height > 0) {
                const uint64_t key = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(t)) << 8) ^ static_cast<uint64_t>(t->UniqueID);
                int32_t index = -1;
                for (size_t k = 0; k < out.images.size(); ++k)
                    if (out.images[k].key == key) index = static_cast<int32_t>(k);
                if (index < 0) {
                    AtlasState& state = atlasStates()[key];
                    render::UiImage image;
                    image.key = key;
                    image.width = static_cast<uint32_t>(t->Width);
                    image.height = static_cast<uint32_t>(t->Height);
                    image.bytesPerPixel = static_cast<uint32_t>(t->BytesPerPixel);
                    image.pixels = t->Pixels;
                    // new glyphs: ImGui marks the texture until its own renderer took them, and they grow the used rectangle
                    image.changed = t->Status != ImTextureStatus_OK || state.width != t->Width || state.height != t->Height ||
                                    std::memcmp(&state.used, &t->UsedRect, sizeof(ImTextureRect)) != 0;
                    state.width = t->Width;
                    state.height = t->Height;
                    state.used = t->UsedRect;
                    index = static_cast<int32_t>(out.images.size());
                    out.images.push_back(image);
                }
                c.image = index;
            }
        } else if (cmd.TexRef._TexID != ImTextureID_Invalid) {
            c.texture.value = res.textureView(cmd.TexRef._TexID);
        }
        out.commands.push_back(c);
    }
    return out;
}

// Draws a document into its render texture (UiDocument::targetTexture), or leaves the texture's last picture there
// (UiDocument::renderInterval).
bool drawIntoTexture(UiWorld::Doc& d, const UiDocument& c, uint64_t frame, bool always, const render::ViewOverlay& view, ImGuiResources& res) {
    uint32_t width = 0, height = 0;
    if (!view.renderer || !view.renderer->renderTextureSize(c.targetTexture, width, height)) return false;
    UiInstance& ui = *d.ui;
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    ui.setView(w, h);
    d.origin = {0.0f, 0.0f};
    d.scale = ui.scale();
    d.drawnSize = ui.size();
    UiWorld::Doc::TexturePicture& picture = d.picture;
    const uint64_t passes = view.renderer->uiTexturesDrawn();
    const bool fresh = picture.texture != c.targetTexture || picture.size.x != w || picture.size.y != h || picture.stamp != d.stamp || !picture.complete ||
                       picture.passes == passes;  // (its last picture was queued in a frame that nobody rendered)
    if (!always && d.used <= 0.0f && !uiDocumentRenderDue(c, d.entity, frame, picture.request, fresh)) return true;
    static ImDrawList* list = nullptr;  // (one at a time: built, converted, queued)
    if (!list) list = IM_NEW(ImDrawList)(view.draw->_Data);
    const ImVec4 clip(0.0f, 0.0f, w, h);
    beginMaskList(*list, *view.draw, clip);
    DrawParams p;
    p.draw = list;
    p.origin = ImVec2(0.0f, 0.0f);
    p.scale = d.scale;
    p.clip = clip;
    p.pixels = 1.0f;
    drawInstance(ui, p);
    render::UiTextureDraw draw = textureDraw(*list, res);
    draw.renderTexture = c.targetTexture;
    draw.label = "UI " + std::to_string(d.entity);
    view.renderer->queueUiTexture(std::move(draw));
    picture = {c.targetTexture, {w, h}, d.stamp, c.renderRequest, passes, view.renderer->loadingAssets() == 0};
    return true;
}

// Where the pointer reaches the documents in render textures: every model whose material shows a document's texture, as
// the cameras on the screen see it (UiSurface.h).
void collectSurfaces(UiWorld& world, const render::ViewOverlay& view) {
    std::vector<std::pair<UiWorld::Doc*, uint64_t>> wanted;  // documents a pointer can use, and their textures
    World& w = world.world();
    struct Components {
        Components() = default;
        explicit Components(const ComponentRegistry& r)
            : document(r, kUiDocumentName), transform(r, kTransformName), model(r, kModelName), serverOnly(r, kServerOnlyName), values(r, kMaterialValuesName) {}
        ComponentHandle<UiDocument> document;
        ComponentHandle<Transform> transform;
        ComponentHandle<Model> model;
        ComponentHandle<ServerOnly> serverOnly;
        ComponentHandle<MaterialValues> values;
    };
    const Components& components = resolvedComponents<Components>(w.registry());
    for (UiWorld::Doc& d : world.docs()) {
        if (!d.drawn) continue;
        const auto* c = static_cast<const UiDocument*>(w.get(components.document.id, d.entity));
        if (!c || !c->targetTexture) continue;
        d.surface = UiSurface{};
        d.surface.valid = true;  // (never the screen's own mapping, also while no mesh shows it)
        d.surface.documentSize = d.drawnSize;
        if (world.interactive()) wanted.emplace_back(&d, c->targetTexture);
    }
    if (wanted.empty() || (!view.camera && view.cameraCount == 0)) return;
    SurfaceMeshes& meshes = SurfaceMeshes::instance();
    meshes.trim();

    std::vector<UiSurface::View> views;
    const auto cameras = std::make_shared<std::vector<render::SurfaceCamera>>();  // of `views`, for the materials
    const auto addView = [&](const render::SceneView& camera, float x, float y, float width, float height) {
        views.push_back(surfaceView(camera.viewProj(), x, y, width, height));
        const auto pixels = [&](float size) { return static_cast<uint32_t>(std::max(std::round(size * view.inputScale), 1.0f)); };
        cameras->emplace_back(camera, pixels(width), pixels(height));
    };
    for (size_t i = 0; i < view.cameraCount; ++i) {
        const render::ViewOverlayCamera& part = view.cameras[i];
        if (part.view) addView(*part.view, part.x * view.width, part.y * view.height, part.width * view.width, part.height * view.height);
    }
    if (views.empty() && view.camera) addView(*view.camera, 0.0f, 0.0f, view.width, view.height);

    render::SceneRenderer& renderer = *view.renderer;
    auto poseOf = [&](EntityId e, UiSurface::Part& part, Transform& pose) {
        const auto* t = static_cast<const Transform*>(w.get(components.transform.id, e));
        if (!t) return false;
        pose = *t;
        if (view.client) view.client->sampleTransform(e, pose);
        part.entity = e;
        part.position = pose.position;
        part.rotation = pose.rotation;
        part.scale = pose.scale;
        return true;
    };
    // what a model shows, by its material (and mesh, when the mesh brings the materials)
    struct Shown {
        size_t document = 0;             // of `wanted`
        render::MaterialHandle material = 0;
        std::vector<uint32_t> parts;     // of the mesh (empty: all of it)
        bool twoSided = false;
    };
    std::map<std::pair<uint64_t, uint64_t>, std::vector<Shown>> shownBy;
    std::vector<bool> found(wanted.size(), false);
    auto find = [&](const Model& model, const MaterialValues* values, std::vector<Shown>& out) {
        const auto drawnWith = [&](uint64_t asset) {
            const render::MaterialHandle material = renderer.materialFor(asset);
            return values ? renderer.texturedMaterial(material, *values) : material;
        };
        const auto add = [&](render::MaterialHandle material, int part) {
            for (size_t i = 0; i < wanted.size(); ++i) {
                bool twoSided = false;
                if (!renderer.materialShows(material, wanted[i].second, &twoSided)) continue;
                auto it = std::find_if(out.begin(), out.end(), [&](const Shown& s) { return s.document == i && s.material == material; });
                if (it == out.end()) it = out.insert(out.end(), Shown{i, material, {}, twoSided});
                if (part >= 0) it->parts.push_back(static_cast<uint32_t>(part));
            }
        };
        if (model.material != static_cast<uint64_t>(BuiltinMaterial::DefaultLit)) return add(drawnWith(model.material), -1);
        const std::vector<SubMesh> parts = renderer.submeshes(renderer.meshFor(model.mesh));
        for (size_t k = 0; k < parts.size(); ++k)
            if (parts[k].material) add(drawnWith(parts[k].material), static_cast<int>(k));
    };
    auto shows = [&](const Model& model) -> const std::vector<Shown>& {
        const bool meshMaterials = model.material == static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
        const auto [it, added] = shownBy.try_emplace({model.material, meshMaterials ? model.mesh : 0});
        if (added) find(model, nullptr, it->second);
        return it->second;
    };
    const std::vector<Shown>* last = nullptr;
    std::vector<Shown> own;  // of an entity with textures of its own
    uint64_t lastMaterial = 0, lastMesh = 0;
    if (components.model.id != kInvalidComponent && components.transform.id != kInvalidComponent)
        for (EntityId e : w.entitiesWith(components.model.id)) {
            const auto& model = *static_cast<const Model*>(w.get(components.model.id, e));
            if (model.mesh == 0 || model.material == 0) continue;
            if (!last || model.material != lastMaterial || model.mesh != lastMesh) {
                last = &shows(model);
                lastMaterial = model.material;
                lastMesh = model.mesh;
            }
            const std::vector<Shown>* shown = last;
            const auto* values = components.values.id != kInvalidComponent ? static_cast<const MaterialValues*>(w.get(components.values.id, e)) : nullptr;
            if (values) {
                // its textures can bring a screen, or take the material's away
                bool textures = false, screen = !last->empty();
                for (int i = 0; i < MaterialValues::kSlots; ++i) {
                    const uint64_t texture = values->texture(i);
                    textures |= texture != 0;
                    screen |= texture != 0 && std::any_of(wanted.begin(), wanted.end(), [&](const auto& d) { return d.second == texture; });
                }
                if (textures && screen) {
                    own.clear();
                    find(model, values, own);
                    shown = &own;
                }
            }
            if (shown->empty()) continue;
            if (components.serverOnly.id != kInvalidComponent && w.has(components.serverOnly.id, e)) continue;
            for (const Shown& s : *shown) {
                UiSurface::Part part;
                Transform pose;
                if (!poseOf(e, part, pose)) continue;
                found[s.document] = true;
                part.mesh = meshes.get(model.mesh, s.parts);
                if (!part.mesh) continue;  // still being read
                part.twoSided = s.twoSided;
                SkinPose skin;
                if (SkinPoseSource* source = skinPoseSource(); source && !part.mesh->skin.empty() && source->pose(w, e, skin))
                    poseSurface(part, skin.matrices, skin.boneCount);
                // the material may show the texture elsewhere than the mesh's UVs say
                const render::DrawItem item = render::makeDrawItem(renderer, pose, &model);
                if (std::shared_ptr<const render::SurfaceUv> uv = renderer.surfaceUv(s.material, wanted[s.document].second, item.instance, values))
                    part.shown = [uv = std::move(uv), cameras](const UiSurface::Place& place, UiSurface::Shown& out) {
                        render::SurfacePoint p;
                        p.position = place.position;
                        p.objectPosition = place.local;
                        p.bindPosition = place.bind;
                        p.normal = place.normal;
                        p.uv[0] = place.uv.x;
                        p.uv[1] = place.uv.y;
                        p.front = place.front;
                        float at[2];
                        if (place.view >= cameras->size() || !uv->at((*cameras)[place.view], p, at, &out.wrap)) return false;
                        out.uv = {at[0], at[1]};
                        return true;
                    };
                wanted[s.document].first->surface.parts.push_back(std::move(part));
            }
        }
    for (size_t i = 0; i < wanted.size(); ++i) {
        UiWorld::Doc& d = *wanted[i].first;
        d.surface.views = views;
        if (found[i]) continue;
        // no model shows it (a decal, a material of game code): the Plane it would cover on the document's entity
        UiSurface::Part part;
        Transform pose;
        d.surface.guessed = true;
        part.mesh = planeSurfaceMesh();
        if (poseOf(d.entity, part, pose)) d.surface.parts.push_back(std::move(part));
    }
}

}  // namespace

void drawWorld(UiWorld& world, const render::ViewOverlay& view) {
    ImGuiResources& res = ImGuiResources::instance();
    res.setRenderer(view.renderer);
    world.resources().fonts = &res;
    world.setView(view.width, view.height, view.inputScale);
    if (!world.interactive()) {  // previews: no system runs, so the drawing keeps them current
        world.sync();
        world.update(view.dt);
    }
    World& w = world.world();
    struct Components {  // resolved once per registry, not every frame (me/world/ComponentRegistry.h)
        Components() = default;
        explicit Components(const ComponentRegistry& r) : document(r, kUiDocumentName), transform(r, kTransformName) {}
        ComponentHandle<UiDocument> document;
        ComponentHandle<Transform> transform;
    };
    const Components& components = resolvedComponents<Components>(w.registry());
    const ComponentId docId = components.document.id;
    const ComponentId transformId = components.transform.id;
    // Parts of the screen (split screen, UiSplitScreen.h): a document with a camera is in that camera's part;
    // world-space documents without one are seen through the screen's camera, or with split screen only through
    // every part.
    struct Region {
        float x, y, width, height;  // overlay coordinates
        const render::SceneView* camera;
    };
    std::vector<UiScreenPart> parts(view.cameraCount);
    for (size_t i = 0; i < view.cameraCount; ++i)
        parts[i] = {view.cameras[i].camera, view.cameras[i].x, view.cameras[i].y, view.cameras[i].width, view.cameras[i].height};
    std::vector<int> partsOfDoc;
    std::vector<Region> regions;
    const uint64_t frame = world.nextFrame();
    for (UiWorld::Doc& d : world.docs()) {
        d.drawn = false;
        if (!d.visible()) {
            d.picture = {};  // (shown again: drawn at once)
            continue;
        }
        UiInstance& ui = *d.ui;
        const auto* c = static_cast<const UiDocument*>(w.get(docId, d.entity));
        if (!c) continue;
        d.surface.valid = false;
        if (c->targetTexture) {  // into a render texture that materials show, not over the view
            d.drawn = drawIntoTexture(d, *c, frame, !world.interactive(), view, res);  // (previews show edits at once)
            continue;
        }
        regions.clear();
        uiDocumentParts(c->camera, (d.flags & kUiWorldSpace) != 0, parts, partsOfDoc);
        for (int i : partsOfDoc) {
            if (i < 0) {
                regions.push_back({view.x, view.y, view.width, view.height, view.camera});
                continue;
            }
            const render::ViewOverlayCamera& part = view.cameras[i];
            regions.push_back({view.x + part.x * view.width, view.y + part.y * view.height, part.width * view.width, part.height * view.height, part.view});
        }
        for (const Region& r : regions) {
            if (r.width < 1.0f || r.height < 1.0f) continue;
            if (d.flags & kUiWorldSpace) {
                // at the entity: projected with the camera, sized by distance (or constant)
                if (!r.camera) continue;
                const auto* t = static_cast<const Transform*>(w.get(transformId, d.entity));
                if (!t) continue;
                Transform pose = *t;
                if (view.client) view.client->sampleTransform(d.entity, pose);
                const Vec3 at = (pose.position + c->worldOffset) - r.camera->cameraPosition;
                if (c->maxDistance > 0.0f && lengthSq(at) > c->maxDistance * c->maxDistance) continue;
                const render::Mat4 vp = r.camera->viewProjFromCamera();
                float sx, sy, depth;
                if (!render::projectToScreen(vp, at, sx, sy, depth)) continue;
                const float wClip = vp.m[0][3] * at.x + vp.m[1][3] * at.y + vp.m[2][3] * at.z + vp.m[3][3];
                const Vec2 size = ui.document().scaler.reference;
                float scale;
                if (d.flags & kUiConstantSize) scale = ui.document().scaler.factor(r.width, r.height);
                else scale = c->worldScale * std::fabs(r.camera->projection.m[1][1]) * r.height / (2.0f * std::max(wClip, 1e-3f));
                if (scale * size.y < 1.0f) continue;  // too small to see
                ui.setFixedSize(size, scale);
                // the document's bottom center sits on the point
                d.origin = {r.x - view.x + sx * r.width - size.x * 0.5f * scale, r.y - view.y + sy * r.height - size.y * scale};
                d.scale = scale;
            } else {
                ui.setView(r.width, r.height);
                d.origin = {r.x - view.x, r.y - view.y};
                d.scale = ui.scale();
            }
            d.drawnSize = ui.size();
            DrawParams p;
            p.draw = view.draw;
            p.origin = ImVec2(view.x + d.origin.x, view.y + d.origin.y);
            p.scale = d.scale;
            p.clip = ImVec4(r.x, r.y, r.x + r.width, r.y + r.height);
            drawInstance(ui, p);
            d.drawn = true;  // (input goes to where it was drawn last)
        }
    }
    collectSurfaces(world, view);
    // the debug HUD of game code (C# DebugHud) over the documents
    world.hud().draw(view.draw, view.x, view.y, view.width, view.height, 1.0f);
    world.resources().fonts = nullptr;
}

}  // namespace me::ui
