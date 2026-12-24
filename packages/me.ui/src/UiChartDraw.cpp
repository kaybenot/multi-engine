#include "me/ui/UiChartDraw.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

namespace me::ui {

// ============================================================================ drawing

namespace {

ImU32 fade(ImU32 c, float opacity) {
    const uint32_t a = static_cast<uint32_t>(static_cast<float>((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(opacity, 0.0f, 1.0f) + 0.5f);
    return (c & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
}

ImU32 withAlpha(ImU32 c, float alpha) { return fade(c, alpha); }

float niceStep(float range) {
    if (range <= 0.0f) return 1.0f;
    const float raw = range / 4.0f;
    const float mag = std::pow(10.0f, std::floor(std::log10(raw)));
    const float n = raw / mag;
    return (n < 1.5f ? 1.0f : n < 3.0f ? 2.0f : n < 7.0f ? 5.0f : 10.0f) * mag;
}

struct Plot {
    ImDrawList* d;
    const ChartDesc& desc;
    const ChartData& data;
    const ChartStyle& st;
    ImFont* font;
    float fs;
    float x0, y0, x1, y1;  // the plot area
    float lo = 0, hi = 1;

    float Y(float v) const { return y1 - std::clamp((v - lo) / (hi - lo), -0.02f, 1.02f) * (y1 - y0); }
    ImU32 color(int k) const {
        if (k < 8 && st.seriesColors[k]) return fade(st.seriesColors[k], st.opacity);
        return fade(st.palette[k % 6], st.opacity);
    }
    ImU32 thresholdColor(size_t k) const {
        if (k < 8 && st.thresholdColors[k]) return fade(st.thresholdColors[k], st.opacity);
        const size_t n = desc.thresholds.size();
        return fade(n >= 2 && k == n - 1 ? st.bad : st.warn, st.opacity);
    }
    // the color of a value by the thresholds it passes (the highest one)
    ImU32 valueColor(float v, int series) const {
        if (!desc.colorByThreshold || desc.thresholds.empty()) return color(series);
        int best = -1;
        for (size_t k = 0; k < desc.thresholds.size(); ++k)
            if (v > desc.thresholds[k].value && (best < 0 || desc.thresholds[k].value > desc.thresholds[static_cast<size_t>(best)].value))
                best = static_cast<int>(k);
        return best < 0 ? fade(st.good, st.opacity) : thresholdColor(static_cast<size_t>(best));
    }
    void text(float x, float y, ImU32 c, const char* t) const { d->AddText(font, fs, ImVec2(std::round(x), std::round(y)), c, t); }
    float textWidth(const char* t) const { return font->CalcTextSizeA(fs, FLT_MAX, 0.0f, t).x; }
};

// the value of series s at slot j of the window (newest on the right); false: no value there
bool slotValue(const ChartData& data, size_t s, uint32_t j, float& out) {
    const ChartSeriesData& sd = data.series[s];
    const int64_t i = static_cast<int64_t>(j) - static_cast<int64_t>(data.window - sd.count);
    if (i < 0 || i >= static_cast<int64_t>(sd.count) || sd.values.empty()) return false;
    out = sd.at(static_cast<uint32_t>(i));
    return true;
}

}  // namespace

void drawChart(ImDrawList* d, ImVec2 min, ImVec2 max, const ChartDesc& desc, const ChartData& data, const ChartStyle& st, const ImVec2* hover) {
    if (!d || max.x - min.x < 4 || max.y - min.y < 4) return;
    ImFont* font = st.font ? st.font : ImGui::GetFont();
    const float s = st.scale, fs = st.fontSize;
    const bool spark = desc.kind == ChartKind::Sparkline;
    const bool histogram = desc.kind == ChartKind::Histogram;
    if (st.background) d->AddRectFilled(min, max, fade(st.background, st.opacity), st.radius);
    char buf[64];
    // ---- the value range
    float dmin = FLT_MAX, dmax = -FLT_MAX;
    thread_local float bins[256];
    int binCount = 0;
    float hlo = 0, hhi = 1;  // histogram: the values' range
    if (histogram) {
        binCount = std::clamp(desc.bins, 1, 256);
        std::fill(bins, bins + binCount, 0.0f);
        if (!data.series.empty() && data.series[0].count > 0) {
            const ChartSeriesData& sd = data.series[0];
            hlo = FLT_MAX;
            hhi = -FLT_MAX;
            for (uint32_t i = 0; i < sd.count; ++i) {
                hlo = std::min(hlo, sd.at(i));
                hhi = std::max(hhi, sd.at(i));
            }
            if (desc.range == ChartRange::Fixed && desc.max > desc.min) {
                hlo = desc.min;
                hhi = desc.max;
            } else if (desc.range == ChartRange::AutoWithMin) {
                hhi = std::max(hhi, desc.max);
            }
            if (hhi <= hlo) hhi = hlo + std::max(1.0f, std::fabs(hlo) * 1e-5f);
            for (uint32_t i = 0; i < sd.count; ++i) {
                const int b = std::clamp(static_cast<int>((sd.at(i) - hlo) / (hhi - hlo) * binCount), 0, binCount - 1);
                bins[b] += 1.0f;
            }
        }
        dmin = 0;
        dmax = *std::max_element(bins, bins + binCount);
    } else if (desc.kind == ChartKind::StackedBars) {
        for (uint32_t j = 0; j < data.window; ++j) {
            float sum = 0;
            bool any = false;
            for (size_t k = 0; k < data.series.size(); ++k) {
                float v;
                if (slotValue(data, k, j, v)) {
                    sum += std::max(v, 0.0f);
                    any = true;
                }
            }
            if (any) {
                dmin = std::min(dmin, 0.0f);
                dmax = std::max(dmax, sum);
            }
        }
    } else {
        for (const ChartSeriesData& sd : data.series)
            for (uint32_t i = 0; i < sd.count; ++i) {
                dmin = std::min(dmin, sd.at(i));
                dmax = std::max(dmax, sd.at(i));
            }
    }
    if (dmin > dmax) dmin = dmax = 0;  // no values
    float lo, hi;
    if (histogram) {
        lo = 0;
        hi = std::max(dmax, 1.0f);
    } else if (desc.range == ChartRange::Fixed) {
        lo = desc.min;
        hi = desc.max;
    } else {
        lo = spark ? dmin : std::min(0.0f, dmin);
        if (desc.range == ChartRange::AutoWithMin) lo = std::min(lo, desc.min);
        hi = dmax;
        if (desc.range == ChartRange::AutoWithMin) hi = std::max(hi, desc.max);
        if (!spark) hi += (hi - lo) * 0.08f;
    }
    if (hi <= lo) hi = lo + 1.0f;
    // steps a float of this size can still count (values around -1e9: lo + 1 is lo)
    hi = std::max(hi, lo + std::max(std::fabs(lo), std::fabs(hi)) * 1e-5f);
    float step = niceStep(hi - lo);
    if (!spark && desc.range != ChartRange::Fixed && !histogram) hi = std::ceil(hi / step - 1e-4f) * step;
    // ---- the plot area: labels on the left, histogram ranges below
    const float pad = (spark ? 1.0f : 4.0f) * s;
    float labelW = 0;
    if (desc.axisLabels && !spark) {
        for (float v = std::ceil(lo / step) * step; v <= hi + step * 0.01f; v += step) {
            formatChartValue(buf, sizeof buf, v, histogram ? std::string_view() : std::string_view(data.unit));
            labelW = std::max(labelW, font->CalcTextSizeA(fs, FLT_MAX, 0.0f, buf).x);
        }
        labelW += 4.0f * s;
    }
    Plot p{d, desc, data, st, font, fs, min.x + pad + labelW, min.y + pad + (desc.axisLabels && !spark ? fs * 0.5f : 0.0f), max.x - pad,
           max.y - pad - (histogram && desc.axisLabels ? fs + 2 * s : (desc.axisLabels && !spark ? fs * 0.5f : 0.0f))};
    p.lo = lo;
    p.hi = hi;
    if (p.x1 - p.x0 < 2 || p.y1 - p.y0 < 2) return;
    const ImU32 textColor = fade(st.text, st.opacity);
    // ---- grid and axis labels
    if (!spark && (desc.grid || desc.axisLabels)) {
        for (float v = std::ceil(lo / step) * step; v <= hi + step * 0.01f; v += step) {
            const float y = p.Y(v);
            if (desc.grid) d->AddLine(ImVec2(p.x0, y), ImVec2(p.x1, y), fade(st.grid, st.opacity), 1.0f);
            if (desc.axisLabels) {
                formatChartValue(buf, sizeof buf, v, histogram ? std::string_view() : std::string_view(data.unit));
                p.text(p.x0 - 4.0f * s - p.textWidth(buf), y - fs * 0.5f, textColor, buf);
            }
        }
    }
    const float sw = (p.x1 - p.x0) / static_cast<float>(std::max<uint32_t>(data.window, 1));
    const float gap = sw > 3.0f * s ? std::max(1.0f, sw * 0.15f) : 0.0f;
    const float base = p.Y(std::max(lo, 0.0f));
    const float lineW = std::max(1.0f, desc.lineWidth * s);
    thread_local ImVec2 pts[1024];
    // ---- the series
    switch (desc.kind) {
        case ChartKind::Line:
        case ChartKind::Area:
        case ChartKind::Sparkline:
            for (size_t k = 0; k < data.series.size(); ++k) {
                const ChartSeriesData& sd = data.series[k];
                if (sd.count == 0) continue;
                const uint32_t first = data.window - sd.count;
                for (uint32_t i = 0; i < sd.count; ++i) pts[i] = ImVec2(p.x0 + (static_cast<float>(first + i) + 0.5f) * sw, p.Y(sd.at(i)));
                const ImU32 c = p.color(static_cast<int>(k));
                if (desc.kind == ChartKind::Area)
                    for (uint32_t i = 0; i + 1 < sd.count; ++i)
                        d->AddQuadFilled(pts[i], pts[i + 1], ImVec2(pts[i + 1].x, base), ImVec2(pts[i].x, base), withAlpha(c, 0.35f));
                if (desc.colorByThreshold && !desc.thresholds.empty()) {
                    for (uint32_t i = 0; i + 1 < sd.count; ++i)
                        d->AddLine(pts[i], pts[i + 1], p.valueColor(std::max(sd.at(i), sd.at(i + 1)), static_cast<int>(k)), lineW);
                } else if (sd.count >= 2) {
                    d->AddPolyline(pts, static_cast<int>(sd.count), c, lineW);
                }
                if (spark) d->AddCircleFilled(pts[sd.count - 1], lineW * 1.6f, p.valueColor(sd.last, static_cast<int>(k)), 8);
            }
            break;
        case ChartKind::Bars: {
            const size_t n = std::max<size_t>(data.series.size(), 1);
            const float bw = (sw - gap) / static_cast<float>(n);
            for (size_t k = 0; k < data.series.size(); ++k)
                for (uint32_t j = 0; j < data.window; ++j) {
                    float v;
                    if (!slotValue(data, k, j, v)) continue;
                    const float x = p.x0 + static_cast<float>(j) * sw + gap * 0.5f + bw * static_cast<float>(k);
                    const float y = p.Y(v);
                    d->AddRectFilled(ImVec2(x, std::min(y, base)), ImVec2(x + std::max(bw, 1.0f), std::max(y, base)), p.valueColor(v, static_cast<int>(k)));
                }
            break;
        }
        case ChartKind::StackedBars:
            for (uint32_t j = 0; j < data.window; ++j) {
                float acc = std::max(lo, 0.0f);
                const float x = p.x0 + static_cast<float>(j) * sw + gap * 0.5f;
                for (size_t k = 0; k < data.series.size(); ++k) {
                    float v;
                    if (!slotValue(data, k, j, v) || v <= 0) continue;
                    d->AddRectFilled(ImVec2(x, p.Y(acc + v)), ImVec2(x + std::max(sw - gap, 1.0f), p.Y(acc)), p.color(static_cast<int>(k)));
                    acc += v;
                }
            }
            break;
        case ChartKind::Histogram: {
            const float bw = (p.x1 - p.x0) / static_cast<float>(binCount);
            const float bgap = bw > 3.0f * s ? std::max(1.0f, bw * 0.1f) : 0.0f;
            for (int b = 0; b < binCount; ++b) {
                if (bins[b] <= 0) continue;
                const float x = p.x0 + static_cast<float>(b) * bw + bgap * 0.5f;
                const float center = hlo + (static_cast<float>(b) + 0.5f) / static_cast<float>(binCount) * (hhi - hlo);
                d->AddRectFilled(ImVec2(x, p.Y(bins[b])), ImVec2(x + std::max(bw - bgap, 1.0f), base), p.valueColor(center, 0));
            }
            if (desc.axisLabels) {
                formatChartValue(buf, sizeof buf, hlo, data.unit);
                p.text(p.x0, p.y1 + 2 * s, textColor, buf);
                formatChartValue(buf, sizeof buf, hhi, data.unit);
                p.text(p.x1 - p.textWidth(buf), p.y1 + 2 * s, textColor, buf);
            }
            break;
        }
    }
    // ---- thresholds (histogram: vertical, at the value)
    for (size_t k = 0; k < desc.thresholds.size(); ++k) {
        const ChartThresholdDesc& t = desc.thresholds[k];
        const ImU32 c = p.thresholdColor(k);
        if (histogram) {
            if (t.value < hlo || t.value > hhi) continue;
            const float x = p.x0 + (t.value - hlo) / (hhi - hlo) * (p.x1 - p.x0);
            d->AddLine(ImVec2(x, p.y0), ImVec2(x, p.y1), c, 1.0f);
            if (!t.label.empty() && !spark) p.text(x + 3 * s, p.y0, c, t.label.c_str());
            continue;
        }
        if (t.value < lo || t.value > hi) continue;
        const float y = p.Y(t.value);
        for (float x = p.x0; x < p.x1; x += 6.0f * s) d->AddLine(ImVec2(x, y), ImVec2(std::min(x + 3.0f * s, p.x1), y), c, 1.0f);  // dashed
        if (!t.label.empty() && !spark) p.text(p.x1 - p.textWidth(t.label.c_str()) - 2 * s, y - fs - 1 * s, c, t.label.c_str());
    }
    // ---- legend: names and the newest values
    if (desc.legend && !spark && !data.series.empty()) {
        float y = p.y0 + 2 * s;
        for (size_t k = 0; k < data.series.size(); ++k) {
            const ChartSeriesData& sd = data.series[k];
            const float sq = fs * 0.6f;
            d->AddRectFilled(ImVec2(p.x0 + 4 * s, y + (fs - sq) * 0.5f), ImVec2(p.x0 + 4 * s + sq, y + (fs + sq) * 0.5f), p.color(static_cast<int>(k)), 2.0f * s);
            const int n = std::snprintf(buf, sizeof buf, "%s ", sd.name.c_str());
            if (n > 0 && static_cast<size_t>(n) < sizeof buf) formatChartValue(buf + n, sizeof buf - n, sd.last, data.unit);
            // a shadow keeps it readable over bars
            p.text(p.x0 + 8 * s + sq + 1, y + 1, fade(IM_COL32(0, 0, 0, 200), st.opacity), buf);
            p.text(p.x0 + 8 * s + sq, y, textColor, buf);
            y += fs + 2 * s;
        }
    }
    // ---- the values under the pointer
    if (hover && desc.hoverValue && hover->x >= p.x0 && hover->x < p.x1 && hover->y >= min.y && hover->y < max.y && !data.series.empty()) {
        float lines = 0, width = 0;
        char rows[8][64];
        int rowCount = 0;
        if (histogram) {
            const int b = std::clamp(static_cast<int>((hover->x - p.x0) / (p.x1 - p.x0) * binCount), 0, binCount - 1);
            char a[24], c[24];
            formatChartValue(a, sizeof a, hlo + (hhi - hlo) * b / binCount, data.unit);
            formatChartValue(c, sizeof c, hlo + (hhi - hlo) * (b + 1) / binCount, data.unit);
            std::snprintf(rows[rowCount++], 64, "%s .. %s: %.0f", a, c, static_cast<double>(bins[b]));
        } else {
            const uint32_t j = std::min(static_cast<uint32_t>((hover->x - p.x0) / sw), data.window - 1);
            d->AddLine(ImVec2(p.x0 + (static_cast<float>(j) + 0.5f) * sw, p.y0), ImVec2(p.x0 + (static_cast<float>(j) + 0.5f) * sw, p.y1),
                       fade(IM_COL32(255, 255, 255, 90), st.opacity), 1.0f);
            for (size_t k = 0; k < data.series.size() && rowCount < 8; ++k) {
                float v;
                if (!slotValue(data, k, j, v)) continue;
                char value[32];
                formatChartValue(value, sizeof value, v, data.unit);
                std::snprintf(rows[rowCount++], 64, "%s: %s", data.series[k].name.c_str(), value);
            }
        }
        for (int r = 0; r < rowCount; ++r) width = std::max(width, p.textWidth(rows[r]));
        lines = static_cast<float>(rowCount);
        if (rowCount > 0) {
            ImVec2 at(hover->x + 12 * s, hover->y + 12 * s);
            const ImVec2 size(width + 8 * s, lines * (fs + 2 * s) + 6 * s);
            if (at.x + size.x > max.x) at.x = hover->x - size.x - 8 * s;
            if (at.y + size.y > max.y) at.y = std::max(min.y, max.y - size.y);
            d->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), fade(IM_COL32(16, 19, 26, 235), st.opacity), 4 * s);
            for (int r = 0; r < rowCount; ++r) p.text(at.x + 4 * s, at.y + 3 * s + r * (fs + 2 * s), textColor, rows[r]);
        }
    }
}

}  // namespace me::ui
