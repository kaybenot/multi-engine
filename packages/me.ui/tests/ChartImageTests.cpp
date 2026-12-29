// Image tests of the Chart drawing (UiChartDraw.h) and of rich text (UiTextDraw.h): every chart kind is drawn with ImGui into a draw list,
// the triangles are rasterized on the CPU (vertex colors times the font atlas, alpha blended) and
// pixels where the chart must show something are checked: bar colors by thresholds, stacked parts,
// filled areas, histogram bins, lines and sparklines, theme colors, labels. No GPU: the same image
// on every machine and backend (the UI renderer only draws ImGui's triangles). Borders of boxes are checked by their triangles.
//
//   chart_tests [--images DIR]     DIR: writes every image as .ppm (to look at)
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>  // ImDrawListSharedData

#include "me/core/Performance.h"
#include "me/ui/UiChartDraw.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiMask.h"
#include "me/ui/UiMaskDraw.h"
#include "me/ui/UiRichText.h"
#include "me/ui/UiTextDraw.h"
#include "me/testing/Check.h"

using namespace me::ui;

namespace {

std::string g_images;

constexpr int W = 320, H = 160;

struct Rgba {
    float r = 0, g = 0, b = 0, a = 0;
};

struct Image {
    std::vector<Rgba> px = std::vector<Rgba>(static_cast<size_t>(W * H));
    Rgba at(int x, int y) const { return px[static_cast<size_t>(std::clamp(y, 0, H - 1) * W + std::clamp(x, 0, W - 1))]; }
};

Rgba toRgba(ImU32 c) {
    return {static_cast<float>((c >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f, static_cast<float>((c >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f,
            static_cast<float>((c >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f, static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f};
}

float sampleAtlas(const ImTextureData* tex, ImVec2 uv) {
    if (!tex || !tex->Pixels) return 1.0f;
    const int x = std::clamp(static_cast<int>(uv.x * tex->Width), 0, tex->Width - 1);
    const int y = std::clamp(static_cast<int>(uv.y * tex->Height), 0, tex->Height - 1);
    const unsigned char* p = static_cast<const unsigned char*>(tex->Pixels);
    if (tex->Format == ImTextureFormat_Alpha8) return p[y * tex->Width + x] / 255.0f;
    return p[(y * tex->Width + x) * 4 + 3] / 255.0f;  // white glyphs: alpha carries the shape
}

// What the UI renderer does with ImGui's output: triangles, vertex colors times the texture, "over" blending.
void rasterize(const ImDrawData* data, Image& img) {
    for (const ImDrawList* list : data->CmdLists) {
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback) continue;
            const ImTextureData* tex = cmd.TexRef._TexData;
            for (unsigned int e = 0; e + 2 < cmd.ElemCount; e += 3) {
                const ImDrawVert& a = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + e]];
                const ImDrawVert& b = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + e + 1]];
                const ImDrawVert& c = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + e + 2]];
                const float area = (b.pos.x - a.pos.x) * (c.pos.y - a.pos.y) - (b.pos.y - a.pos.y) * (c.pos.x - a.pos.x);
                if (std::fabs(area) < 1e-6f) continue;
                const int x0 = std::max(0, static_cast<int>(std::floor(std::max(std::min({a.pos.x, b.pos.x, c.pos.x}), cmd.ClipRect.x))));
                const int y0 = std::max(0, static_cast<int>(std::floor(std::max(std::min({a.pos.y, b.pos.y, c.pos.y}), cmd.ClipRect.y))));
                const int x1 = std::min(W - 1, static_cast<int>(std::ceil(std::min(std::max({a.pos.x, b.pos.x, c.pos.x}), cmd.ClipRect.z))));
                const int y1 = std::min(H - 1, static_cast<int>(std::ceil(std::min(std::max({a.pos.y, b.pos.y, c.pos.y}), cmd.ClipRect.w))));
                const Rgba ca = toRgba(a.col), cb = toRgba(b.col), cc = toRgba(c.col);
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x) {
                        const float px = x + 0.5f, py = y + 0.5f;
                        float w0 = ((b.pos.x - px) * (c.pos.y - py) - (b.pos.y - py) * (c.pos.x - px)) / area;
                        float w1 = ((c.pos.x - px) * (a.pos.y - py) - (c.pos.y - py) * (a.pos.x - px)) / area;
                        float w2 = 1.0f - w0 - w1;
                        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                        const ImVec2 uv(a.uv.x * w0 + b.uv.x * w1 + c.uv.x * w2, a.uv.y * w0 + b.uv.y * w1 + c.uv.y * w2);
                        const float t = sampleAtlas(tex, uv);
                        Rgba s{ca.r * w0 + cb.r * w1 + cc.r * w2, ca.g * w0 + cb.g * w1 + cc.g * w2, ca.b * w0 + cb.b * w1 + cc.b * w2,
                               (ca.a * w0 + cb.a * w1 + cc.a * w2) * t};
                        Rgba& d = img.px[static_cast<size_t>(y * W + x)];
                        d = {s.r * s.a + d.r * (1 - s.a), s.g * s.a + d.g * (1 - s.a), s.b * s.a + d.b * (1 - s.a), s.a + d.a * (1 - s.a)};
                    }
            }
        }
    }
}

void writePpm(const Image& img, const std::string& name) {
    if (g_images.empty()) return;
    std::filesystem::create_directories(g_images);
    std::ofstream out(std::filesystem::path(g_images) / (name + ".ppm"), std::ios::binary);
    out << "P6\n" << W << " " << H << "\n255\n";
    for (const Rgba& p : img.px) {
        const unsigned char rgb[3] = {static_cast<unsigned char>(std::clamp(p.r, 0.0f, 1.0f) * 255), static_cast<unsigned char>(std::clamp(p.g, 0.0f, 1.0f) * 255),
                                      static_cast<unsigned char>(std::clamp(p.b, 0.0f, 1.0f) * 255)};
        out.write(reinterpret_cast<const char*>(rgb), 3);
    }
}

// Draws one chart over the whole image (a frame of ImGui of its own) and rasterizes it.
Image render(const char* name, const ChartDesc& desc, const ChartData& data, const ChartStyle& style, const ImVec2* hover = nullptr) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(W, H);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ChartStyle s = style;
    if (!s.font) s.font = ImGui::GetFont();
    drawChart(ImGui::GetBackgroundDrawList(), ImVec2(0, 0), ImVec2(W, H), desc, data, s, hover);
    ImGui::Render();
    Image img;
    rasterize(ImGui::GetDrawData(), img);
    writePpm(img, name);
    return img;
}

bool near(const Rgba& p, ImU32 c, float tolerance = 0.06f) {
    const Rgba e = toRgba(c);
    return std::fabs(p.r - e.r) <= tolerance && std::fabs(p.g - e.g) <= tolerance && std::fabs(p.b - e.b) <= tolerance && p.a > 0.9f;
}
bool empty(const Rgba& p) { return p.a < 0.02f; }

ChartDesc plain(ChartKind kind, float min, float max) {
    ChartDesc d;
    d.kind = kind;
    d.range = ChartRange::Fixed;
    d.min = min;
    d.max = max;
    d.axisLabels = false;
    d.grid = false;
    d.hoverValue = false;
    return d;
}

ChartData dataOf(const ChartDesc& desc, std::initializer_list<std::vector<float>> series) {
    ChartDesc d = desc;
    d.series.clear();
    int k = 0;
    for (const auto& s : series) {
        (void)s;
        d.series.push_back({"S" + std::to_string(k++), "", {}});
    }
    ChartData data;
    data.configure(d);
    k = 0;
    for (const auto& s : series) data.series[static_cast<size_t>(k++)].setData(s);
    return data;
}

// a pixel inside slot j of a window of n slots, at height v of 0..10 (plot = the whole image minus 4 px padding)
int slotX(int j, int n) { return static_cast<int>(4 + (j + 0.5f) * (W - 8) / n); }
int valueY(float v, float max) { return static_cast<int>(H - 4 - v / max * (H - 8)); }

void testBarsByThreshold() {
    ChartDesc d = plain(ChartKind::Bars, 0, 50);
    d.window = 3;
    d.thresholds = {{16.7f, {}, ""}, {33.3f, {}, ""}};
    d.colorByThreshold = true;
    const ChartData data = dataOf(d, {{10, 20, 40}});
    ChartStyle st;
    const Image img = render("bars", d, data, st);
    CHECK(near(img.at(slotX(0, 3), valueY(5, 50)), st.good));   // under the first threshold
    CHECK(near(img.at(slotX(1, 3), valueY(15, 50)), st.warn));  // over 16.7
    CHECK(near(img.at(slotX(2, 3), valueY(35, 50)), st.bad));   // over 33.3
    CHECK(empty(img.at(slotX(0, 3), valueY(14, 50))));          // above the first bar
    // the threshold lines are dashed across the plot: some pixels on the 33.3 line have the "bad" color
    int onLine = 0;
    const Rgba badColor = toRgba(st.bad);
    for (int x = 4; x < 60; ++x)
        for (int dy = -1; dy <= 1; ++dy) {  // a 1 px anti-aliased line: partly covered pixels, red over the empty plot
            const Rgba p = img.at(x, valueY(33.3f, 50) + dy);
            onLine += p.a > 0.25f && std::fabs(p.r / p.a - badColor.r) < 0.2f && p.g / p.a < 0.4f ? 1 : 0;
        }
    CHECK(onLine >= 10);
}

void testLineAndArea() {
    ChartDesc d = plain(ChartKind::Line, 0, 10);
    d.window = 4;
    d.lineWidth = 3.0f;
    const ChartData data = dataOf(d, {{5, 5, 5, 5}});
    ChartStyle st;
    const Image line = render("line", d, data, st);
    CHECK(near(line.at(W / 2, valueY(5, 10)), st.palette[0], 0.1f));
    CHECK(empty(line.at(W / 2, valueY(2.5f, 10))));  // nothing under a line
    d.kind = ChartKind::Area;
    const Image area = render("area", d, data, st);
    const Rgba under = area.at(W / 2, valueY(2.5f, 10));
    const Rgba c = toRgba(st.palette[0]);
    CHECK(std::fabs(under.a - 0.35f) < 0.06f && std::fabs(under.b / under.a - c.b) < 0.1f);  // filled at 35% of the series color
    CHECK(empty(area.at(W / 2, valueY(8, 10))));
}

void testStackedBars() {
    ChartDesc d = plain(ChartKind::StackedBars, 0, 10);
    d.window = 2;
    const ChartData data = dataOf(d, {{2, 2}, {3, 3}});
    ChartStyle st;
    const Image img = render("stacked", d, data, st);
    CHECK(near(img.at(slotX(1, 2), valueY(1, 10)), st.palette[0]));  // the first series at the bottom
    CHECK(near(img.at(slotX(1, 2), valueY(4, 10)), st.palette[1]));  // the second on top of it (2 .. 5)
    CHECK(empty(img.at(slotX(1, 2), valueY(6, 10))));
}

void testHistogram() {
    ChartDesc d = plain(ChartKind::Histogram, 0, 10);
    d.bins = 10;
    d.window = 100;
    std::vector<float> values;
    for (int i = 0; i < 80; ++i) values.push_back(0.5f);
    for (int i = 0; i < 20; ++i) values.push_back(9.5f);
    const ChartData data = dataOf(d, {values});
    ChartStyle st;
    const Image img = render("histogram", d, data, st);
    const int bin0 = static_cast<int>(4 + 0.5f * (W - 8) / 10), bin9 = static_cast<int>(4 + 9.5f * (W - 8) / 10);
    CHECK(near(img.at(bin0, valueY(78, 80)), st.palette[0]));  // 80 of 80: the full height
    CHECK(near(img.at(bin9, valueY(18, 80)), st.palette[0]));  // 20
    CHECK(empty(img.at(bin9, valueY(30, 80))));
    CHECK(empty(img.at(slotX(5, 10), valueY(1, 80))));         // nothing in the middle bins
}

void testSparklineAndTheme() {
    ChartDesc d;
    d.kind = ChartKind::Sparkline;
    d.window = 10;
    d.lineWidth = 3.0f;
    ChartData data = dataOf(d, {{1, 2, 3, 4, 5, 6, 7, 8, 9, 10}});
    ChartStyle st;
    st.palette[0] = IM_COL32(255, 0, 255, 255);  // a theme's $chart1
    const Image img = render("sparkline", d, data, st);
    // a rising line from bottom left to top right (sparklines use the values' own range, padding 1)
    CHECK(near(img.at(static_cast<int>(1 + 9.5f * (W - 2) / 10), 1 + 1), st.palette[0], 0.2f) ||
          near(img.at(static_cast<int>(1 + 9.5f * (W - 2) / 10), 2 + 1), st.palette[0], 0.2f));
    int colored = 0;
    for (const Rgba& p : img.px) colored += near(p, st.palette[0], 0.15f) ? 1 : 0;
    CHECK(colored > W);  // a line across the image
    // series colors win over the palette
    st.seriesColors[0] = IM_COL32(0, 255, 0, 255);
    const Image own = render("sparkline-own", d, data, st);
    int green = 0;
    for (const Rgba& p : own.px) green += near(p, st.seriesColors[0], 0.15f) ? 1 : 0;
    CHECK(green > W);
}

void testLabelsAndLegend() {
    ChartDesc d;
    d.kind = ChartKind::Line;
    d.window = 20;
    d.legend = true;
    d.series = {{"Ping", "", {}}};
    ChartData data;
    data.configure(d);
    for (int i = 0; i < 20; ++i) data.series[0].push(20.0f + static_cast<float>(i));
    data.unit = "ms";
    ChartStyle st;
    st.text = IM_COL32(255, 255, 255, 255);
    const ImVec2 hover(W * 0.6f, H * 0.5f);
    const Image img = render("labels", d, data, st, &hover);
    // axis labels on the left: white pixels in the first 20 columns
    int text = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < 20; ++x) text += img.at(x, y).a > 0.5f && img.at(x, y).r > 0.8f ? 1 : 0;
    CHECK(text > 20);
    char buf[32];
    formatChartValue(buf, sizeof buf, 16.66f, "ms");
    CHECK(std::string(buf) == "16.7 ms");
    formatChartValue(buf, sizeof buf, 3.0f * 1024 * 1024, "B");
    CHECK(std::string(buf) == "3.0 MB");
    formatChartValue(buf, sizeof buf, 12.5f, "%");
    CHECK(std::string(buf) == "12.5%");
    formatChartValue(buf, sizeof buf, 1234567.0f, "");
    CHECK(std::string(buf) == "1.23M");
}

// The CPU cost of drawing what the performance overlay's full level shows: frame-time bars with
// thresholds (240 values), stacked CPU / GPU / waiting bars (240), a ping line (240), with labels.
void testCost() {
    ChartDesc bars;
    bars.kind = ChartKind::Bars;
    bars.window = 240;
    bars.series = {{"Frame time", "", {}}};
    bars.range = ChartRange::AutoWithMin;
    bars.max = 33.3f;
    bars.thresholds = {{16.7f, {}, "60 FPS"}, {33.3f, {}, "30 FPS"}};
    bars.colorByThreshold = true;
    ChartDesc stacked = bars;
    stacked.kind = ChartKind::StackedBars;
    stacked.series = {{"CPU", "", {}}, {"GPU", "", {}}, {"Wait", "", {}}};
    stacked.legend = true;
    ChartDesc line = bars;
    line.kind = ChartKind::Line;
    line.series = {{"Ping", "", {}}};
    line.thresholds.clear();
    ChartData a, b, c;
    a.fillPreview(bars);
    b.fillPreview(stacked);
    c.fillPreview(line);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    ChartStyle st;
    constexpr int kFrames = 300;
    double total = 0;
    for (int f = 0; f < kFrames; ++f) {
        ImGui::NewFrame();
        st.font = ImGui::GetFont();
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const auto t0 = std::chrono::steady_clock::now();
        drawChart(dl, ImVec2(20, 20), ImVec2(500, 140), bars, a, st);
        drawChart(dl, ImVec2(20, 150), ImVec2(500, 270), stacked, b, st);
        drawChart(dl, ImVec2(20, 280), ImVec2(500, 360), line, c, st);
        total += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ImGui::Render();
    }
    const double ms = total / kFrames;
    std::printf("  three overlay charts (240 values each): %.3f ms CPU per frame\n", ms);
#if defined(NDEBUG) && !defined(__EMSCRIPTEN__)
    CHECK(ms < 0.2);  // the budget of the whole overlay (optimized desktop builds; Debug and WebAssembly are slower)
#endif
}

}  // namespace

// Text measured with ImGui's default font, like the game measures it.
class ImGuiMeasure final : public UiResources {
public:
    Vec2 measureText(AssetId, float size, std::string_view text, float) override {
        const ImVec2 s = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text.data(), text.data() + text.size());
        return {s.x, size};
    }
    float lineHeight(AssetId, float size) override { return size; }
};

// Rich text: colors, faux italic (slanted glyphs), links (underlined in the link color), inline icons.
void testRichText() {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(W, H);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGuiMeasure res;
    TextLayoutParams p;
    p.size = 40.0f;
    p.rich = true;
    p.icon = [](std::string_view) -> AssetId { return 5; };
    TextLayout red, italic, upright, link;
    layoutText("<color=#ff0000>IIII</color>", p, res, red);
    layoutText("<i>I</i>", p, res, italic);
    layoutText("I", p, res, upright);
    layoutText("<link=a>__</link><icon=x>", p, res, link);
    ImDrawList* d = ImGui::GetBackgroundDrawList();
    TextDrawStyle st;
    st.color = IM_COL32(255, 255, 255, 255);
    st.linkColor = IM_COL32(0, 255, 0, 255);
    st.origin = ImVec2(10, 10);
    drawTextLayout(d, red, st);
    st.origin = ImVec2(10, 60);
    drawTextLayout(d, upright, st);
    st.origin = ImVec2(60, 60);
    drawTextLayout(d, italic, st);
    st.origin = ImVec2(10, 110);
    drawTextLayout(d, link, st);
    ImGui::Render();
    Image img;
    rasterize(ImGui::GetDrawData(), img);
    writePpm(img, "rich-text");

    // the red run is red
    int redPixels = 0, whiteInRed = 0;
    for (int y = 10; y < 50; ++y)
        for (int x = 10; x < 10 + static_cast<int>(red.size.x); ++x) {
            const Rgba c = img.at(x, y);
            if (c.a > 0.5f && c.r > 0.8f && c.g < 0.2f) ++redPixels;
            if (c.a > 0.5f && c.g > 0.8f) ++whiteInRed;
        }
    CHECK(redPixels > 20 && whiteInRed == 0);
    // an upright 'I' has its ink at the same x at the top and the bottom; a slanted one leans right at the top
    auto inkX = [&](int x0, int x1, int y) {
        float sum = 0.0f, n = 0.0f;
        for (int x = x0; x < x1; ++x)
            if (img.at(x, y).a > 0.5f) {
                sum += static_cast<float>(x);
                n += 1.0f;
            }
        return n > 0 ? sum / n - static_cast<float>(x0) : -1.0f;
    };
    const float top = 60.0f + upright.lines[0].baseline - 18.0f, bottom = 60.0f + upright.lines[0].baseline - 7.0f;  // the stem
    const float uTop = inkX(10, 50, static_cast<int>(top)), uBottom = inkX(10, 50, static_cast<int>(bottom));
    const float iTop = inkX(60, 110, static_cast<int>(top)), iBottom = inkX(60, 110, static_cast<int>(bottom));
    CHECK(uTop >= 0 && uBottom >= 0 && iTop >= 0 && iBottom >= 0);
    CHECK(std::fabs(uTop - uBottom) < 1.0f);
    CHECK(iTop - iBottom > 1.5f);  // 0.2 per unit of height over 11 pixels
    // the link is underlined in the link color; the icon without a texture is a box in the text's color
    const int underline = 110 + static_cast<int>(std::round(link.lines[0].baseline + 4.0f));
    bool green = false;
    for (int y = underline - 2; y <= underline + 2; ++y) green |= near(img.at(15, y), IM_COL32(0, 255, 0, 255), 0.1f);
    CHECK(green);
    const TextRun& icon = link.runs.back();
    CHECK(icon.icon == 5 && std::fabs(icon.iconSize.x - 40.0f) < 0.01f);
    bool box = false;
    for (int y = 110; y < 160; ++y) box |= img.at(10 + static_cast<int>(icon.x) + 1, y).a > 0.5f;
    CHECK(box);
}

// Masks (UiMaskDraw.h): a red square and a white text line drawn into a list of their own, cut against an ellipse and a
// star, then rasterized: the shape's inside is red, the square's corners are empty, nothing leaks out of a concave star.
void testMasks() {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(W, H);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    ImDrawList own(bg->_Data);
    // left: an ellipse on 10..150 x 10..150; right: a 5-pointed star on 170..310 x 10..150
    const Rect left{10, 10, 140, 140}, right{170, 10, 140, 140};
    std::vector<Vec2> ellipse, star;
    maskOutline(MaskDesc{MaskShape::Ellipse, {}}, left, 0, 1, ellipse);
    MaskDesc starMask{MaskShape::Polygon, {}};
    for (int i = 0; i < 10; ++i) {
        const float a = -1.5707963f + 6.2831853f * static_cast<float>(i) / 10.0f, r = (i % 2) ? 0.2f : 0.5f;
        starMask.points.push_back({0.5f + std::cos(a) * r, 0.5f + std::sin(a) * r});
    }
    maskOutline(starMask, right, 0, 1, star);
    for (const auto& [rect, outline] : {std::pair{left, ellipse}, std::pair{right, star}}) {
        beginMaskList(own, *bg, ImVec4(0, 0, W, H));
        own.AddRectFilled(ImVec2(rect.x, rect.y), ImVec2(rect.right(), rect.bottom()), IM_COL32(255, 0, 0, 255));
        own.AddText(ImGui::GetFont(), 14.0f, ImVec2(rect.x + 2, rect.y + 64), IM_COL32(255, 255, 255, 255), "MASKED TEXT LINE");
        appendMasked(own, *bg, outline);
    }
    ImGui::Render();
    Image img;
    rasterize(ImGui::GetDrawData(), img);
    writePpm(img, "masks");
    auto red = [&](int x, int y) {
        const Rgba p = img.at(x, y);
        return p.a > 0.9f && p.r > 0.9f && p.g < 0.1f;
    };
    auto empty = [&](int x, int y) { return img.at(x, y).a < 0.05f; };
    CHECK(red(80, 30) && red(80, 140) && red(15, 100));  // inside the ellipse, near its edges
    CHECK(empty(12, 12) && empty(147, 147) && empty(147, 12));  // the square's corners
    CHECK(empty(5, 80) && empty(155, 80));  // nothing outside the square either
    float textLight = 0.0f;  // the white text is cut by the same outline: some of it shows inside
    for (int x = 20; x < 140; ++x)
        for (int y = 66; y < 78; ++y) textLight = std::max(textLight, img.at(x, y).g);
    CHECK(textLight > 0.5f);
    CHECK(red(240, 100) && red(240, 20));  // the star's middle and its top point
    CHECK(empty(175, 15) && empty(240, 140) && empty(305, 145));  // between its points
    // the inner corners: just inside the star's concave notch at the top right is empty, the arm next to it is red
    CHECK(empty(270, 40));
    CHECK(red(295, 60));
    int leaked = 0;  // nothing of the right square outside the star's bounds
    for (int y = 0; y < H; ++y)
        for (int x = 165; x < W; ++x)
            if (!pointInPolygon(star, {x + 0.5f, y + 0.5f}) && img.at(x, y).a > 0.5f) ++leaked;
    CHECK(leaked < 40);  // (only rasterizer edge pixels)
}

// Values whose steps a float cannot count from 0 to 1: the grid still ends.
void testLargeValues() {
    for (const float value : {-1e9f, 1e9f, -3e30f}) {
        ChartDesc d = plain(ChartKind::Line, value, value);
        d.grid = d.axisLabels = true;
        ChartStyle st;
        render("large-fixed", d, dataOf(d, {{value, value, value}}), st);
        d.range = ChartRange::Auto;
        render("large-auto", d, dataOf(d, {{value, value, value}}), st);
        d.kind = ChartKind::Histogram;
        render("large-histogram", d, dataOf(d, {{value, value, value}}), st);
    }
}

// The UI's own draw lists live as long as their ImGui context. A game closes its window (and the context) before the
// program's statics are destroyed: a list left behind then reads the context's freed memory, a crash on exit.
void testOwnDrawLists() {
    ImGuiContext* before = ImGui::GetCurrentContext();
    for (int run = 0; run < 2; ++run) {  // (the second context often gets the first one's address)
        ImGuiContext* context = ImGui::CreateContext();
        ImGui::SetCurrentContext(context);
        ImGuiIO& io = ImGui::GetIO();
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(W, H);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImDrawListSharedData* shared = ImGui::GetDrawListSharedData();
        const int registered = shared->DrawLists.Size;
        ImDrawList& inner = ownDrawList(1);
        ImDrawList& outer = ownDrawList(0);
        CHECK(&inner != &outer && &ownDrawList(1) == &inner);  // one per index, kept
        CHECK(inner._Data == shared && outer._Data == shared);
        CHECK(shared->DrawLists.Size == registered + 2);
        beginMaskList(inner, *ImGui::GetBackgroundDrawList(), ImVec4(0, 0, W, H));
        inner.AddRectFilled(ImVec2(10, 10), ImVec2(50, 50), IM_COL32_WHITE);
        CHECK(inner.VtxBuffer.Size == 4);
        ImGui::EndFrame();
        // ImGui's hooks run, then it destroys its shared data and asserts that no list is registered there anymore
        ImGui::DestroyContext(context);
    }
    ImGui::SetCurrentContext(before);
    ownDrawList(0);  // main's context has one too when it is destroyed
}

// Borders with rounded corners stay at the edge: nothing of them reaches the middle of the box, whatever the UI's scale. (MSVC's
// optimizer broke ImGui's corners of borders as thick as their radius, from about 3 pixels: white smears over lists and
// checkboxes, only in Windows builds and only on big screens; cmake/Dependencies.cmake.)
void testBorders() {
    int drawn = 0, smeared = 0;
    for (float scale = 0.5f; scale < 4.0f; scale += 0.05f)
        for (float radius = 0.0f; radius <= 12.0f; radius += 1.0f)
            for (float border = 1.0f; border <= 5.0f; border += 1.0f)
                for (const float width : {31.0f, 350.0f}) {  // a checkbox, a drop-down list
                    ImGuiIO& io = ImGui::GetIO();
                    io.DisplaySize = ImVec2(1600, 400);
                    io.DeltaTime = 1.0f / 60.0f;
                    ImGui::NewFrame();
                    ImDrawList* d = ImGui::GetBackgroundDrawList();
                    const float t = border * scale, r = std::max(0.0f, radius * scale - t * 0.5f);
                    const ImVec2 a(20.0f + scale * 7.3f, 20.0f + scale * 3.1f), b(a.x + width * scale, a.y + 46.0f * scale);
                    // (as UiRender's box() draws them)
                    const int first = d->IdxBuffer.Size;
                    d->AddRect(ImVec2(a.x + t * 0.5f, a.y + t * 0.5f), ImVec2(b.x - t * 0.5f, b.y - t * 0.5f), IM_COL32_WHITE, r, t);
                    const float edge = std::max(2.0f * t, radius * scale) + 2.0f;
                    const ImVec2 lo(a.x + edge, a.y + edge), hi(b.x - edge, b.y - edge);
                    bool inside = false;
                    for (int i = first; i + 2 < d->IdxBuffer.Size; i += 3) {
                        const ImVec2 p = d->VtxBuffer[d->IdxBuffer[i]].pos, q = d->VtxBuffer[d->IdxBuffer[i + 1]].pos, s = d->VtxBuffer[d->IdxBuffer[i + 2]].pos;
                        if (std::fabs((q.x - p.x) * (s.y - p.y) - (q.y - p.y) * (s.x - p.x)) < 1e-3f) continue;  // no area
                        for (int u = 0; u <= 8; ++u)
                            for (int v = 0; u + v <= 8; ++v) {
                                const float wp = static_cast<float>(u) / 8.0f, wq = static_cast<float>(v) / 8.0f, ws = 1.0f - wp - wq;
                                const float x = p.x * wp + q.x * wq + s.x * ws, y = p.y * wp + q.y * wq + s.y * ws;
                                inside |= x > lo.x && x < hi.x && y > lo.y && y < hi.y;
                            }
                    }
                    ImGui::EndFrame();
                    if (lo.x >= hi.x || lo.y >= hi.y) continue;  // all border
                    ++drawn;
                    smeared += inside ? 1 : 0;
                }
    CHECK(drawn > 5000);
    if (smeared) std::printf("borders: %d of %d smear into the box\n", smeared, drawn);
    CHECK(smeared == 0);
}

int main(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--images") == 0) g_images = argv[i + 1];
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;  // glyphs are baked into the atlas on the CPU
    io.IniFilename = nullptr;
    testBarsByThreshold();
    testLineAndArea();
    testStackedBars();
    testHistogram();
    testSparklineAndTheme();
    testLabelsAndLegend();
    testLargeValues();
    testCost();
    testRichText();
    testMasks();
    testBorders();
    testOwnDrawLists();
    ImGui::DestroyContext();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
